#include "config.h"
#include "state.h"
#include "nvs_storage.h"
#include "sensors.h"
#include "lcd2004.h"
#include "controls.h"
#include "distiller.h"
#include "net_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

static const char *TAG = "MAIN";
static SystemState g_state = {};
static SemaphoreHandle_t g_state_mutex = nullptr;

static void ui_control_task(void *arg) {
    uint32_t last_lcd_ms = 0;

    while (true) {
        int delta = 0;
        bool short_click = false;
        bool long_click = false;

        controls_poll_encoder(&delta, &short_click, &long_click);

        uint32_t now_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
        bool need_lcd = (now_ms - last_lcd_ms) >= LCD_REFRESH_MS;

        if (delta != 0 || short_click || long_click || need_lcd) {
            SystemState ui_snap;
            bool has_snap = false;

            if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                if (delta != 0 || short_click || long_click) {
                    lcd_handle_encoder(&g_state, delta, short_click, long_click);
                    controls_set_heater_power(g_state.power_pct);
                    need_lcd = true;
                }
                if (need_lcd) {
                    ui_snap = g_state;
                    has_snap = true;
                }
                xSemaphoreGive(g_state_mutex);
            }

            if (has_snap) {
                lcd_update(&ui_snap);
                last_lcd_ms = now_ms;
            }
        }

        vTaskDelay(pdMS_TO_TICKS(25));
    }
}

static void sensor_logic_task(void *arg) {
    uint32_t prev_tick = xTaskGetTickCount();

    while (true) {
        uint32_t cur_tick = xTaskGetTickCount();
        float dt_sec = (float)(cur_tick - prev_tick) * portTICK_PERIOD_MS / 1000.0f;
        if (dt_sec <= 0.0f) dt_sec = 1.0f;
        prev_tick = cur_tick;

        SystemState local_copy;
        if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
            local_copy = g_state;
            xSemaphoreGive(g_state_mutex);
        }

        sensors_update(&local_copy, dt_sec);

        if (xSemaphoreTake(g_state_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
            g_state.temp_raw      = local_copy.temp_raw;
            g_state.sim_temp      = local_copy.sim_temp;
            g_state.ds18b20_ok    = local_copy.ds18b20_ok;
            g_state.pressure_hpa  = local_copy.pressure_hpa;
            g_state.pressure_mmhg = local_copy.pressure_mmhg;
            g_state.bmp_temp      = local_copy.bmp_temp;
            g_state.bmp280_ok     = local_copy.bmp280_ok;

            distiller_step(&g_state, dt_sec);
            xSemaphoreGive(g_state_mutex);
        }

        if (local_copy.test_mode || !local_copy.ds18b20_ok) {
            vTaskDelay(pdMS_TO_TICKS(SENSOR_POLL_MS));
        } else {
            vTaskDelay(pdMS_TO_TICKS(240));
        }
    }
}

static void telemetry_task(void *arg) {
    vTaskDelay(pdMS_TO_TICKS(3000));
    while (true) {
        net_client_send_telemetry(&g_state, g_state_mutex);
        vTaskDelay(pdMS_TO_TICKS(TELEMETRY_SEND_MS));
    }
}

extern "C" void app_main(void) {
    ESP_LOGI(TAG, "Запуск контроллера дистиллятора AlkoZavr...");

    g_state_mutex = xSemaphoreCreateMutex();

    nvs_storage_init(&g_state.cfg);
    distiller_init(&g_state);
    sensors_init();
    controls_init();
    lcd_init();
    net_client_init(&g_state, g_state_mutex);

    buzzer_beep(60);

    xTaskCreatePinnedToCore(ui_control_task, "ui_ctrl", 4096, nullptr, 5, nullptr, 1);
    xTaskCreatePinnedToCore(sensor_logic_task, "sensors", 4096, nullptr, 4, nullptr, 1);
    xTaskCreatePinnedToCore(telemetry_task, "telemetry", 12288, nullptr, 3, nullptr, 0);
}
