#include "controls.h"
#include "config.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "CONTROLS";

static volatile uint8_t ssr_target_pct = 0;
static uint8_t ssr_tick_counter = 0;
static esp_timer_handle_t ssr_timer = nullptr;

static volatile int32_t enc_accum_steps = 0;
static volatile bool flag_short_click = false;
static volatile bool flag_long_click = false;

static const int8_t enc_table[16] = {
     0, -1,  1,  0,
     1,  0,  0, -1,
    -1,  0,  0,  1,
     0,  1, -1,  0
};

static void ssr_pwm_timer_cb(void *arg) {
    uint8_t pct = ssr_target_pct;
    if (pct == 0) {
        gpio_set_level(PIN_SSR_HEATER, 0);
    } else if (pct >= 100) {
        gpio_set_level(PIN_SSR_HEATER, 1);
    } else {
        gpio_set_level(PIN_SSR_HEATER, (ssr_tick_counter < pct) ? 1 : 0);
    }

    ssr_tick_counter++;
    if (ssr_tick_counter >= 100) {
        ssr_tick_counter = 0;
    }
}

static void encoder_scan_task(void *arg) {
    uint8_t prev_ab = ((uint8_t)gpio_get_level(PIN_ENC_CLK) << 1) |
                      (uint8_t)gpio_get_level(PIN_ENC_DT);

    bool btn_pressed = false;
    bool long_fired = false;
    uint32_t press_ms = 0;
    uint32_t release_cooldown_ms = 0;

    while (true) {
        uint8_t a = (uint8_t)gpio_get_level(PIN_ENC_CLK);
        uint8_t b = (uint8_t)gpio_get_level(PIN_ENC_DT);
        uint8_t cur_ab = (a << 1) | b;

        if (cur_ab != prev_ab) {
            uint8_t idx = (prev_ab << 2) | cur_ab;
            enc_accum_steps += enc_table[idx];
            prev_ab = cur_ab;
        }

        if (release_cooldown_ms > 0) {
            release_cooldown_ms -= 2;
        }

        int sw = gpio_get_level(PIN_ENC_SW);
        if (sw == 0) {
            if (!btn_pressed && release_cooldown_ms == 0) {
                btn_pressed = true;
                long_fired = false;
                press_ms = 0;
            } else if (btn_pressed) {
                press_ms += 2;
                if (!long_fired && press_ms >= 1200) {
                    long_fired = true;
                    flag_long_click = true;
                }
            }
        } else {
            if (btn_pressed) {
                if (!long_fired && press_ms >= 40) {
                    flag_short_click = true;
                }
                btn_pressed = false;
                release_cooldown_ms = 180; // Защита от двойного клика при отпускании кнопки
            }
        }

        vTaskDelay(pdMS_TO_TICKS(2));
    }
}

void controls_init(void) {
    gpio_config_t out_conf = {};
    out_conf.pin_bit_mask = (1ULL << PIN_SSR_HEATER) | (1ULL << PIN_BUZZER);
    out_conf.mode = GPIO_MODE_OUTPUT;
    out_conf.pull_down_en = GPIO_PULLDOWN_ENABLE;
    gpio_config(&out_conf);
    gpio_set_level(PIN_SSR_HEATER, 0);
    gpio_set_level(PIN_BUZZER, 0);

    gpio_reset_pin(PIN_ENC_CLK);
    gpio_reset_pin(PIN_ENC_DT);
    gpio_reset_pin(PIN_ENC_SW);

    gpio_config_t enc_conf = {};
    enc_conf.pin_bit_mask = (1ULL << PIN_ENC_CLK) | (1ULL << PIN_ENC_DT) | (1ULL << PIN_ENC_SW);
    enc_conf.mode = GPIO_MODE_INPUT;
    enc_conf.pull_up_en = GPIO_PULLUP_ENABLE;
    enc_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    enc_conf.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&enc_conf);

    ESP_LOGI(TAG, "Уровни энкодера: CLK(%d)=%d, DT(%d)=%d, SW(%d)=%d",
             PIN_ENC_CLK, gpio_get_level(PIN_ENC_CLK),
             PIN_ENC_DT, gpio_get_level(PIN_ENC_DT),
             PIN_ENC_SW, gpio_get_level(PIN_ENC_SW));

    xTaskCreatePinnedToCore(encoder_scan_task, "enc_scan", 2048, nullptr, 6, nullptr, 1);

    esp_timer_create_args_t timer_args = {};
    timer_args.callback = &ssr_pwm_timer_cb;
    timer_args.name = "ssr_pwm";
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &ssr_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(ssr_timer, 20000));
}

void controls_set_heater_power(uint8_t power_pct) {
    if (power_pct > 100) power_pct = 100;
    ssr_target_pct = power_pct;
}

void controls_poll_encoder(int *out_delta, bool *out_short_click, bool *out_long_click) {
    *out_delta = 0;
    *out_short_click = false;
    *out_long_click = false;

    int32_t steps = enc_accum_steps;
    if (steps >= 2 || steps <= -2) {
        *out_delta = steps / 2;
        enc_accum_steps = steps % 2;
    }

    if (flag_short_click) {
        flag_short_click = false;
        *out_short_click = true;
    }
    if (flag_long_click) {
        flag_long_click = false;
        *out_long_click = true;
    }
}

void buzzer_beep(uint16_t duration_ms) {
    gpio_set_level(PIN_BUZZER, 1);
    vTaskDelay(pdMS_TO_TICKS(duration_ms));
    gpio_set_level(PIN_BUZZER, 0);
}

void buzzer_alarm_pattern(void) {
    for (int i = 0; i < 3; i++) {
        gpio_set_level(PIN_BUZZER, 1);
        vTaskDelay(pdMS_TO_TICKS(150));
        gpio_set_level(PIN_BUZZER, 0);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
