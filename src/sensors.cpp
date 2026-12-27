#include "sensors.h"
#include "config.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_rom_sys.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "SENSORS";
static portMUX_TYPE ow_mux = portMUX_INITIALIZER_UNLOCKED;

#define BME_PORT    I2C_NUM_0
#define BME_SDA     GPIO_NUM_21
#define BME_SCL     GPIO_NUM_22
#define BME_ADDR    0x76
#define BME_FREQ_HZ 100000

typedef struct {
    uint16_t dig_T1;
    int16_t  dig_T2;
    int16_t  dig_T3;
    uint16_t dig_P1;
    int16_t  dig_P2;
    int16_t  dig_P3;
    int16_t  dig_P4;
    int16_t  dig_P5;
    int16_t  dig_P6;
    int16_t  dig_P7;
    int16_t  dig_P8;
    int16_t  dig_P9;
    uint8_t  dig_H1;
    int16_t  dig_H2;
    uint8_t  dig_H3;
    int16_t  dig_H4;
    int16_t  dig_H5;
    int8_t   dig_H6;
    int32_t  t_fine;
    bool     is_bme280;
    bool     valid;
} bme280_calib_t;

static i2c_master_bus_handle_t bme_bus = nullptr;
static i2c_master_dev_handle_t bme_dev = nullptr;
static bme280_calib_t bme_cal = {};

// ==================== 1-WIRE (DS18B20) ====================
static bool ow_reset(void) {
    portENTER_CRITICAL(&ow_mux);
    gpio_set_direction(PIN_DS18B20, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_DS18B20, 0);
    esp_rom_delay_us(480);
    gpio_set_direction(PIN_DS18B20, GPIO_MODE_INPUT);
    esp_rom_delay_us(70);
    int presence = gpio_get_level(PIN_DS18B20);
    esp_rom_delay_us(410);
    portEXIT_CRITICAL(&ow_mux);
    return (presence == 0);
}

static void ow_write_bit_unlocked(int bit) {
    gpio_set_direction(PIN_DS18B20, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_DS18B20, 0);
    if (bit) {
        esp_rom_delay_us(6);
        gpio_set_direction(PIN_DS18B20, GPIO_MODE_INPUT);
        esp_rom_delay_us(64);
    } else {
        esp_rom_delay_us(60);
        gpio_set_direction(PIN_DS18B20, GPIO_MODE_INPUT);
        esp_rom_delay_us(10);
    }
}

static int ow_read_bit_unlocked(void) {
    gpio_set_direction(PIN_DS18B20, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_DS18B20, 0);
    esp_rom_delay_us(6);
    gpio_set_direction(PIN_DS18B20, GPIO_MODE_INPUT);
    esp_rom_delay_us(9);
    int bit = gpio_get_level(PIN_DS18B20);
    esp_rom_delay_us(55);
    return bit;
}

static void ow_write_bit(int bit) {
    portENTER_CRITICAL(&ow_mux);
    gpio_set_direction(PIN_DS18B20, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_DS18B20, 0);
    if (bit) {
        esp_rom_delay_us(6);
        gpio_set_direction(PIN_DS18B20, GPIO_MODE_INPUT);
        portEXIT_CRITICAL(&ow_mux);
        esp_rom_delay_us(64);
    } else {
        esp_rom_delay_us(60);
        gpio_set_direction(PIN_DS18B20, GPIO_MODE_INPUT);
        portEXIT_CRITICAL(&ow_mux);
        esp_rom_delay_us(10);
    }
}

static int ow_read_bit(void) {
    portENTER_CRITICAL(&ow_mux);
    gpio_set_direction(PIN_DS18B20, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_DS18B20, 0);
    esp_rom_delay_us(6);
    gpio_set_direction(PIN_DS18B20, GPIO_MODE_INPUT);
    esp_rom_delay_us(9);
    int bit = gpio_get_level(PIN_DS18B20);
    portEXIT_CRITICAL(&ow_mux);
    esp_rom_delay_us(55);
    return bit;
}

static void ow_write_byte(uint8_t data) {
    for (int i = 0; i < 8; i++) {
        ow_write_bit((data >> i) & 0x01);
    }
}

static uint8_t ow_read_byte(void) {
    uint8_t data = 0;
    for (int i = 0; i < 8; i++) {
        if (ow_read_bit()) {
            data |= (1 << i);
        }
    }
    return data;
}

static uint8_t ds18b20_crc8(const uint8_t *addr, uint8_t len) {
    uint8_t crc = 0;
    while (len--) {
        uint8_t inbyte = *addr++;
        for (uint8_t i = 8; i; i--) {
            uint8_t mix = (crc ^ inbyte) & 0x01;
            crc >>= 1;
            if (mix) crc ^= 0x8C;
            inbyte >>= 1;
        }
    }
    return crc;
}

static bool ds18b20_read_temp(float *out_temp) {
    if (!ow_reset()) return false;
    ow_write_byte(0xCC);
    ow_write_byte(0x44);
 
    gpio_set_level(PIN_DS18B20, 1);
    gpio_set_direction(PIN_DS18B20, GPIO_MODE_OUTPUT);
    vTaskDelay(pdMS_TO_TICKS(760));
    gpio_set_direction(PIN_DS18B20, GPIO_MODE_INPUT);

    if (!ow_reset()) return false;
    ow_write_byte(0xCC);
    ow_write_byte(0xBE);

    uint8_t scratchpad[9];
    for (int i = 0; i < 9; i++) {
        scratchpad[i] = ow_read_byte();
    }

    if (ds18b20_crc8(scratchpad, 8) != scratchpad[8]) {
        ESP_LOGW(TAG, "DS18B20 ошибка CRC");
        return false;
    }

    int16_t raw = (scratchpad[1] << 8) | scratchpad[0];
    float temp = (float)raw / 16.0f;

    if (temp < -55.0f || temp > 125.0f || temp == 85.0f) {
        return false;
    }

    *out_temp = temp;
    return true;
}

// ==================== БЛОК BME280 / BMP280 (1-в-1 из рабочего теста) ====================
static esp_err_t bme_read_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *buf, size_t len) {
    return i2c_master_transmit_receive(dev, &reg, 1, buf, len, 100);
}

static esp_err_t bme_write_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val) {
    uint8_t data[2] = {reg, val};
    return i2c_master_transmit(dev, data, sizeof(data), 100);
}

static esp_err_t bme280_init(i2c_master_dev_handle_t dev, bme280_calib_t *cal) {
    uint8_t id = 0;
    esp_err_t err = bme_read_reg(dev, 0xD0, &id, 1);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "BME/BMP 0xD0 err=%s (id=0x%02X)", esp_err_to_name(err), id);
        return err;
    }

    if (id == 0x60) {
        cal->is_bme280 = true;
        ESP_LOGI(TAG, "Чип: BME280 (ID=0x60)");
    } else if (id == 0x58) {
        cal->is_bme280 = false;
        ESP_LOGI(TAG, "Чип: BMP280 (ID=0x58)");
    } else {
        ESP_LOGW(TAG, "Неизвестный ID чипа: 0x%02X", id);
        return ESP_FAIL;
    }

    bme_write_reg(dev, 0xE0, 0xB6);
    vTaskDelay(pdMS_TO_TICKS(10));

    uint8_t buf[24];
    if (bme_read_reg(dev, 0x88, buf, 24) != ESP_OK) return ESP_FAIL;

    cal->dig_T1 = (buf[1] << 8) | buf[0];
    cal->dig_T2 = (buf[3] << 8) | buf[2];
    cal->dig_T3 = (buf[5] << 8) | buf[4];
    cal->dig_P1 = (buf[7] << 8) | buf[6];
    cal->dig_P2 = (buf[9] << 8) | buf[8];
    cal->dig_P3 = (buf[11] << 8) | buf[10];
    cal->dig_P4 = (buf[13] << 8) | buf[12];
    cal->dig_P5 = (buf[15] << 8) | buf[14];
    cal->dig_P6 = (buf[17] << 8) | buf[16];
    cal->dig_P7 = (buf[19] << 8) | buf[18];
    cal->dig_P8 = (buf[21] << 8) | buf[20];
    cal->dig_P9 = (buf[23] << 8) | buf[22];

    if (cal->is_bme280) {
        bme_read_reg(dev, 0xA1, &cal->dig_H1, 1);
        uint8_t hbuf[7];
        bme_read_reg(dev, 0xE1, hbuf, 7);
        cal->dig_H2 = (hbuf[1] << 8) | hbuf[0];
        cal->dig_H3 = hbuf[2];
        cal->dig_H4 = (hbuf[3] << 4) | (hbuf[4] & 0x0F);
        cal->dig_H5 = (hbuf[5] << 4) | (hbuf[4] >> 4);
        cal->dig_H6 = (int8_t)hbuf[6];

        bme_write_reg(dev, 0xF2, 0x01);
    }

    bme_write_reg(dev, 0xF4, 0x27);
    bme_write_reg(dev, 0xF5, 0x80);

    cal->valid = true;
    return ESP_OK;
}

static esp_err_t bme280_read_data(i2c_master_dev_handle_t dev, bme280_calib_t *cal,
                                  float *temp_c, float *press_hpa, float *hum_pct) {
    uint8_t data[8];
    size_t len = cal->is_bme280 ? 8 : 6;
    if (bme_read_reg(dev, 0xF7, data, len) != ESP_OK) return ESP_FAIL;

    int32_t adc_P = ((int32_t)data[0] << 12) | ((int32_t)data[1] << 4) | (data[2] >> 4);
    int32_t adc_T = ((int32_t)data[3] << 12) | ((int32_t)data[4] << 4) | (data[5] >> 4);

    int32_t var1 = ((((adc_T >> 3) - ((int32_t)cal->dig_T1 << 1))) * ((int32_t)cal->dig_T2)) >> 11;
    int32_t var2 = (((((adc_T >> 4) - ((int32_t)cal->dig_T1)) * ((adc_T >> 4) - ((int32_t)cal->dig_T1))) >> 12) *
                    ((int32_t)cal->dig_T3)) >> 14;
    cal->t_fine = var1 + var2;
    *temp_c = ((cal->t_fine * 5 + 128) >> 8) / 100.0f;

    int64_t p_var1 = ((int64_t)cal->t_fine) - 128000;
    int64_t p_var2 = p_var1 * p_var1 * (int64_t)cal->dig_P6;
    p_var2 = p_var2 + ((p_var1 * (int64_t)cal->dig_P5) << 17);
    p_var2 = p_var2 + (((int64_t)cal->dig_P4) << 35);
    p_var1 = ((p_var1 * p_var1 * (int64_t)cal->dig_P3) >> 8) + ((p_var1 * (int64_t)cal->dig_P2) << 12);
    p_var1 = (((((int64_t)1) << 47) + p_var1)) * ((int64_t)cal->dig_P1) >> 33;
    if (p_var1 == 0) {
        *press_hpa = 0;
    } else {
        int64_t p = 1048576 - adc_P;
        p = (((p << 31) - p_var2) * 3125) / p_var1;
        p_var1 = (((int64_t)cal->dig_P9) * (p >> 13) * (p >> 13)) >> 25;
        p_var2 = (((int64_t)cal->dig_P8) * p) >> 19;
        p = ((p + p_var1 + p_var2) >> 8) + (((int64_t)cal->dig_P7) << 4);
        *press_hpa = (p / 256.0f) / 100.0f;
    }

    if (cal->is_bme280) {
        int32_t adc_H = ((int32_t)data[6] << 8) | data[7];
        int32_t v_x1 = (cal->t_fine - ((int32_t)76800));
        v_x1 = (((((adc_H << 14) - (((int32_t)cal->dig_H4) << 20) - (((int32_t)cal->dig_H5) * v_x1)) +
                  ((int32_t)16384)) >> 15) *
                (((((((v_x1 * ((int32_t)cal->dig_H6)) >> 10) *
                     (((v_x1 * ((int32_t)cal->dig_H3)) >> 11) + ((int32_t)32768))) >> 10) +
                   ((int32_t)2097152)) * ((int32_t)cal->dig_H2) + 8192) >> 14));
        v_x1 = (v_x1 - (((((v_x1 >> 15) * (v_x1 >> 15)) >> 7) * ((int32_t)cal->dig_H1)) >> 4));
        v_x1 = (v_x1 < 0 ? 0 : v_x1);
        v_x1 = (v_x1 > 419430400 ? 419430400 : v_x1);
        *hum_pct = (v_x1 >> 12) / 1024.0f;
    } else {
        *hum_pct = 0.0f;
    }

    return ESP_OK;
}

// ==================== ПУБЛИЧНЫЙ ИНТЕРФЕЙС ====================
void sensors_init(void) {
    gpio_config_t io_conf = {};
    io_conf.pin_bit_mask = (1ULL << PIN_DS18B20);
    io_conf.mode = GPIO_MODE_INPUT;
    io_conf.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&io_conf);

    i2c_master_bus_config_t bus_cfg = {};
    bus_cfg.i2c_port = BME_PORT;
    bus_cfg.sda_io_num = BME_SDA;
    bus_cfg.scl_io_num = BME_SCL;
    bus_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    bus_cfg.glitch_ignore_cnt = 7;
    bus_cfg.flags.enable_internal_pullup = true;
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &bme_bus));

    i2c_device_config_t dev_cfg = {};
    dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address = BME_ADDR;
    dev_cfg.scl_speed_hz = BME_FREQ_HZ;
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bme_bus, &dev_cfg, &bme_dev));

    bme280_init(bme_dev, &bme_cal);
}

void sensors_update(SystemState *st, float dt_seconds) {
    static uint32_t last_bmp_log_ms = 0;
    static uint8_t ds_fail_cnt = 0;

    if (!bme_cal.valid) {
        bme280_init(bme_dev, &bme_cal);
    }

    float temp_c = 0.0f, hpa = 0.0f, hum = 0.0f;
    if (bme_cal.valid && bme280_read_data(bme_dev, &bme_cal, &temp_c, &hpa, &hum) == ESP_OK &&
        hpa >= 800.0f && hpa <= 1100.0f) {
        float mmhg = hpa * 0.750062f;
        st->pressure_hpa = hpa;
        st->pressure_mmhg = mmhg;
        st->bmp_temp = temp_c;
        st->bmp280_ok = true;

        uint32_t now_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
        if (last_bmp_log_ms == 0 || (now_ms - last_bmp_log_ms) >= 5000) {
            last_bmp_log_ms = now_ms;
            float p_corr = (mmhg - 760.0f) * 0.037f;
            ESP_LOGI(TAG, "BMP: P = %.1f мм рт.ст. (%.2f гПа), T = %.1f °C, поправка = %+.2f °C",
                     mmhg, hpa, temp_c, p_corr);
        }
    } else {
        bme_cal.valid = false;
        st->bmp280_ok = false;
        if (st->pressure_hpa <= 0.0f) {
            st->pressure_hpa = 1013.25f;
            st->pressure_mmhg = 760.0f;
        }
    }

    if (st->test_mode) {
        ds_fail_cnt = 0;
        if (st->sim_temp < 22.0f) st->sim_temp = 22.0f;

        float heat_rate = (st->sim_temp < 78.0f) ? 0.50f : 0.04f;
        float delta = ((st->power_pct / 100.0f) * heat_rate - 0.015f) * dt_seconds;
        st->sim_temp += delta;

        if (st->sim_temp < 22.0f) st->sim_temp = 22.0f;
        if (st->sim_temp > 101.0f) st->sim_temp = 101.0f;

        st->temp_raw = st->sim_temp;
        st->ds18b20_ok = true;
    } else {
        float t = 0.0f;
        if (ds18b20_read_temp(&t)) {
            ds_fail_cnt = 0;
            st->temp_raw = t;
            st->ds18b20_ok = true;
        } else {
            if (ds_fail_cnt < 255) ds_fail_cnt++;
            ESP_LOGW(TAG, "DS18B20 сбой чтения (%u/5)", ds_fail_cnt);
            if (ds_fail_cnt >= 5) {
                st->ds18b20_ok = false;
            }
        }
    }
}
