#include "lcd2004.h"
#include "config.h"
#include "nvs_storage.h"
#include "controls.h"
#include "distiller.h"
#include "driver/i2c_master.h"
#include "esp_rom_sys.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cstdio>
#include <cstring>
#include <ctime>

static const char *TAG = "LCD2004";

// Биты PCF8574 (Map 0 из рабочего теста)
#define LCD_RS 0x01
#define LCD_EN 0x04
#define LCD_BL 0x08

static i2c_master_bus_handle_t lcd_bus_handle = nullptr;
static i2c_master_dev_handle_t lcd_dev_handle = nullptr;

enum UiScreen : uint8_t {
    UI_MAIN = 0,
    UI_MENU = 1
};

enum MenuItem : uint8_t {
    MENU_START_HEAT = 0,
    MENU_RESET_ALARM,
    MENU_EXIT,
    MENU_STAGE,
    MENU_POWER,
    MENU_TEST_MODE,
    MENU_CAL_100C,
    MENU_ABV_TAILS,
    MENU_T_STOP,
    MENU_DT_WARN,
    MENU_DT_STOP,
    MENU_COUNT
};

static UiScreen current_screen = UI_MAIN;
static uint8_t main_page = 0;
static uint8_t menu_idx = 0;
static bool menu_editing = false;
static uint32_t last_input_tick = 0;
static uint32_t exit_guard_tick = 0;

// ==================== БЛОК LCD 2004 (i2c_master.h, Map 0) ====================
static uint8_t pack_byte(uint8_t nibble, bool rs, bool en) {
    uint8_t b = LCD_BL;
    if (rs) b |= LCD_RS;
    if (en) b |= LCD_EN;
    if (nibble & 0x01) b |= 0x10;
    if (nibble & 0x02) b |= 0x20;
    if (nibble & 0x04) b |= 0x40;
    if (nibble & 0x08) b |= 0x80;
    return b;
}

static void write_nibble(uint8_t nibble, bool rs) {
    if (!lcd_dev_handle) return;
    uint8_t seq[3] = {
        pack_byte(nibble, rs, false),
        pack_byte(nibble, rs, true),
        pack_byte(nibble, rs, false)
    };
    esp_err_t err = i2c_master_transmit(lcd_dev_handle, &seq[0], 1, 100);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LCD I2C err: %s", esp_err_to_name(err));
        return;
    }
    esp_rom_delay_us(20);
    i2c_master_transmit(lcd_dev_handle, &seq[1], 1, 100);
    esp_rom_delay_us(50);
    i2c_master_transmit(lcd_dev_handle, &seq[2], 1, 100);
    esp_rom_delay_us(100);
}

static void send_byte(uint8_t val, bool rs) {
    write_nibble(val >> 4, rs);
    write_nibble(val & 0x0F, rs);
}

static void lcd_cmd(uint8_t cmd) {
    send_byte(cmd, false);
    vTaskDelay(pdMS_TO_TICKS(5));
}

// ==================== ТРАНСЛИТЕРАЦИЯ UTF-8 -> ASCII ====================
static void translit_to_ascii(const char *src, char *dst, size_t max_len) {
    size_t out = 0;
    const unsigned char *p = (const unsigned char *)src;

    while (*p && out < max_len - 1) {
        if (*p < 0x80) {
            dst[out++] = (char)(*p++);
        } else if ((p[0] == 0xD0 || p[0] == 0xD1) && p[1] != 0) {
            uint16_t code = (p[0] << 8) | p[1];
            p += 2;
            const char *rep = "?";
            switch (code) {
                case 0xD090: rep = "A"; break; case 0xD0B0: rep = "a"; break;
                case 0xD091: rep = "B"; break; case 0xD0B1: rep = "b"; break;
                case 0xD092: rep = "V"; break; case 0xD0B2: rep = "v"; break;
                case 0xD093: rep = "G"; break; case 0xD0B3: rep = "g"; break;
                case 0xD094: rep = "D"; break; case 0xD0B4: rep = "d"; break;
                case 0xD095: rep = "E"; break; case 0xD0B5: rep = "e"; break;
                case 0xD081: rep = "Yo"; break; case 0xD191: rep = "yo"; break;
                case 0xD096: rep = "Zh"; break; case 0xD0B6: rep = "zh"; break;
                case 0xD097: rep = "Z"; break; case 0xD0B7: rep = "z"; break;
                case 0xD098: rep = "I"; break; case 0xD0B8: rep = "i"; break;
                case 0xD099: rep = "Y"; break; case 0xD0B9: rep = "y"; break;
                case 0xD09A: rep = "K"; break; case 0xD0BA: rep = "k"; break;
                case 0xD09B: rep = "L"; break; case 0xD0BB: rep = "l"; break;
                case 0xD09C: rep = "M"; break; case 0xD0BC: rep = "m"; break;
                case 0xD09D: rep = "N"; break; case 0xD0BD: rep = "n"; break;
                case 0xD09E: rep = "O"; break; case 0xD0BE: rep = "o"; break;
                case 0xD09F: rep = "P"; break; case 0xD0BF: rep = "p"; break;
                case 0xD0A0: rep = "R"; break; case 0xD180: rep = "r"; break;
                case 0xD0A1: rep = "S"; break; case 0xD181: rep = "s"; break;
                case 0xD0A2: rep = "T"; break; case 0xD182: rep = "t"; break;
                case 0xD0A3: rep = "U"; break; case 0xD183: rep = "u"; break;
                case 0xD0A4: rep = "F"; break; case 0xD184: rep = "f"; break;
                case 0xD0A5: rep = "Kh"; break; case 0xD185: rep = "kh"; break;
                case 0xD0A6: rep = "Ts"; break; case 0xD186: rep = "ts"; break;
                case 0xD0A7: rep = "Ch"; break; case 0xD187: rep = "ch"; break;
                case 0xD0A8: rep = "Sh"; break; case 0xD188: rep = "sh"; break;
                case 0xD0A9: rep = "Sch"; break; case 0xD189: rep = "sch"; break;
                case 0xD0AA: rep = ""; break;  case 0xD18A: rep = ""; break;
                case 0xD0AB: rep = "Y"; break; case 0xD18B: rep = "y"; break;
                case 0xD0AC: rep = "'"; break; case 0xD18C: rep = "'"; break;
                case 0xD0AD: rep = "E"; break; case 0xD18D: rep = "e"; break;
                case 0xD0AE: rep = "Yu"; break; case 0xD18E: rep = "yu"; break;
                case 0xD0AF: rep = "Ya"; break; case 0xD18F: rep = "ya"; break;
                default: rep = " "; break;
            }
            while (*rep && out < max_len - 1) {
                dst[out++] = *rep++;
            }
        } else if (p[0] == 0xC2 && p[1] == 0xB0) {
            dst[out++] = (char)0xDF;
            p += 2;
        } else {
            p++;
        }
    }
    dst[out] = '\0';
}

static void lcd_print_line(uint8_t row, const char *utf8_text) {
    static const uint8_t offsets[] = {0x00, 0x40, 0x14, 0x54};
    char ascii[48];
    char buf[21];
    translit_to_ascii(utf8_text, ascii, sizeof(ascii));
    snprintf(buf, sizeof(buf), "%-20.20s", ascii);

    lcd_cmd(0x80 | offsets[row & 3]);
    for (int i = 0; i < 20; i++) {
        send_byte((uint8_t)buf[i], true);
    }
}

void lcd_init(void) {
    i2c_master_bus_config_t bus_cfg = {};
    bus_cfg.i2c_port = I2C_LCD_PORT;
    bus_cfg.sda_io_num = PIN_LCD_SDA;
    bus_cfg.scl_io_num = PIN_LCD_SCL;
    bus_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    bus_cfg.glitch_ignore_cnt = 7;
    bus_cfg.flags.enable_internal_pullup = true;
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &lcd_bus_handle));

    i2c_device_config_t dev_cfg = {};
    dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address = LCD2004_I2C_ADDR;
    dev_cfg.scl_speed_hz = LCD_FREQ_HZ;
    ESP_ERROR_CHECK(i2c_master_bus_add_device(lcd_bus_handle, &dev_cfg, &lcd_dev_handle));

    vTaskDelay(pdMS_TO_TICKS(60));
    write_nibble(0x03, false);
    vTaskDelay(pdMS_TO_TICKS(10));
    write_nibble(0x03, false);
    vTaskDelay(pdMS_TO_TICKS(5));
    write_nibble(0x03, false);
    write_nibble(0x02, false);

    lcd_cmd(0x28); // 4-bit, 2/4 lines
    lcd_cmd(0x08); // Display OFF
    lcd_cmd(0x01); // Clear
    lcd_cmd(0x06); // Entry mode
    lcd_cmd(0x0C); // Display ON, Cursor OFF

    lcd_print_line(0, "   AlkoZavr v1.0    ");
    lcd_print_line(1, "  Bratsk Distiller  ");
    lcd_print_line(2, "   Zagruzka...      ");
    lcd_print_line(3, "                    ");
}

// ==================== ЛОГИКА МЕНЮ И ЭКРАНОВ ====================
static const char* stage_lcd_name(ProcessStage st) {
    switch (st) {
        case STAGE_STOP:  return "STOP";
        case STAGE_HEAT:  return "NAGREV";
        case STAGE_HEADS: return "GOLOVY";
        case STAGE_BODY:  return "TELO";
        case STAGE_TAILS: return "KHVOSTY";
        case STAGE_ALARM: return "AVARIYA";
        default:          return "???";
    }
}

void lcd_handle_encoder(SystemState *st, int delta, bool short_click, bool long_click) {
    if (delta == 0 && !short_click && !long_click) return;
    uint32_t now = xTaskGetTickCount();
    last_input_tick = now;

    if (long_click) {
        if (current_screen == UI_MENU) {
            current_screen = UI_MAIN;
            menu_editing = false;
            menu_idx = 0;
            exit_guard_tick = now;
        } else {
            distiller_set_stage(st, STAGE_STOP);
            buzzer_beep(150);
        }
        return;
    }

    if (current_screen == UI_MAIN) {
        if (short_click) {
            if ((now - exit_guard_tick) < pdMS_TO_TICKS(300)) {
                return;
            }
            current_screen = UI_MENU;
            menu_idx = 0;
            menu_editing = false;
        } else if (delta != 0) {
            main_page = (main_page == 0) ? 1 : 0;
        }
        return;
    }

    if (short_click) {
        if (menu_idx == MENU_START_HEAT) {
            bool is_running = (st->stage != STAGE_STOP && st->stage != STAGE_ALARM);
            if (is_running) {
                distiller_set_stage(st, STAGE_STOP);
                buzzer_beep(150);
            } else {
                distiller_set_stage(st, STAGE_HEAT);
                buzzer_beep(80);
            }
            menu_editing = false;
            menu_idx = 0;
            current_screen = UI_MAIN;
            exit_guard_tick = now;
            return;
        }
        if (menu_idx == MENU_RESET_ALARM) {
            if (st->has_checkpoint) {
                distiller_resume_from_alarm(st);
            } else {
                distiller_set_stage(st, STAGE_STOP);
            }
            menu_editing = false;
            menu_idx = 0;
            current_screen = UI_MAIN;
            exit_guard_tick = now;
            return;
        }
        if (menu_idx == MENU_EXIT) {
            menu_editing = false;
            menu_idx = 0;
            current_screen = UI_MAIN;
            exit_guard_tick = now;
            return;
        }
        if (menu_idx == MENU_TEST_MODE) {
            st->test_mode = !st->test_mode;
            if (st->test_mode) st->sim_temp = 24.0f;
            return;
        }
        if (menu_idx == MENU_CAL_100C) {
            distiller_calibrate_100c(st);
            return;
        }

        if (menu_editing) {
            menu_editing = false;
            nvs_storage_save(&st->cfg);
        } else {
            menu_editing = true;
        }
        return;
    }

    if (delta != 0) {
        if (!menu_editing) {
            int next = (int)menu_idx + (delta > 0 ? 1 : -1);
            if (next < 0) next = MENU_COUNT - 1;
            if (next >= MENU_COUNT) next = 0;
            menu_idx = (uint8_t)next;
        } else {
            int step = (delta > 0) ? 1 : -1;
            switch (menu_idx) {
                case MENU_STAGE: {
                    int s = (int)st->stage + step;
                    if (s < 0) s = 4;
                    if (s > 4) s = 0;
                    distiller_set_stage(st, (ProcessStage)s);
                    break;
                }
                case MENU_POWER: {
                    int p = (int)st->power_pct + step * 5;
                    if (p < 0) p = 0;
                    if (p > 100) p = 100;
                    st->power_pct = (uint8_t)p;
                    break;
                }
                case MENU_ABV_TAILS:
                    st->cfg.abv_tails_thresh += step * 1.0f;
                    if (st->cfg.abv_tails_thresh < 0.0f) st->cfg.abv_tails_thresh = 0.0f;
                    if (st->cfg.abv_tails_thresh > 70.0f) st->cfg.abv_tails_thresh = 70.0f;
                    break;
                case MENU_T_STOP:
                    st->cfg.temp_stop_max += step * 0.1f;
                    if (st->cfg.temp_stop_max < 85.0f) st->cfg.temp_stop_max = 85.0f;
                    if (st->cfg.temp_stop_max > 102.0f) st->cfg.temp_stop_max = 102.0f;
                    break;
                case MENU_DT_WARN:
                    st->cfg.dt_warn_thresh += step * 0.1f;
                    if (st->cfg.dt_warn_thresh < 0.3f) st->cfg.dt_warn_thresh = 0.3f;
                    if (st->cfg.dt_warn_thresh > 5.0f) st->cfg.dt_warn_thresh = 5.0f;
                    break;
                case MENU_DT_STOP:
                    st->cfg.dt_stop_thresh += step * 0.1f;
                    if (st->cfg.dt_stop_thresh < 0.5f) st->cfg.dt_stop_thresh = 0.5f;
                    if (st->cfg.dt_stop_thresh > 10.0f) st->cfg.dt_stop_thresh = 10.0f;
                    break;
                default:
                    break;
            }
        }
    }
}

void lcd_update(SystemState *st) {
    if (current_screen == UI_MENU &&
        (xTaskGetTickCount() - last_input_tick) > pdMS_TO_TICKS(20000)) {
        current_screen = UI_MAIN;
        menu_editing = false;
        menu_idx = 0;
    }

    char line[32];

    if (current_screen == UI_MAIN) {
        time_t now = 0;
        struct tm timeinfo = {};
        time(&now);
        localtime_r(&now, &timeinfo);

        char time_str[10];
        if (st->ntp_synced || timeinfo.tm_year > (2024 - 1900)) {
            snprintf(time_str, sizeof(time_str), "%02d:%02d:%02d",
                     timeinfo.tm_hour, timeinfo.tm_min, timeinfo.tm_sec);
        } else {
            snprintf(time_str, sizeof(time_str), "--:--:--");
        }

        char flags[4];
        snprintf(flags, sizeof(flags), "%c%c",
                 st->test_mode ? 'T' : ' ',
                 st->server_online ? 'W' : (st->wifi_connected ? 'w' : '-'));
        snprintf(line, sizeof(line), "%-7s %2s %8s",
                 stage_lcd_name(st->stage), flags, time_str);
        lcd_print_line(0, line);

        if (main_page == 0) {
            if (st->ds18b20_ok) {
                snprintf(line, sizeof(line), "T:%5.2f°C (raw:%4.1f)",
                         st->temp_norm, st->temp_raw);
            } else {
                snprintf(line, sizeof(line), "T: OSHIBKA DATCHIKA!");
            }
            lcd_print_line(1, line);

            if (st->abv_stream >= 0.0f) {
                snprintf(line, sizeof(line), "Krep:%4.1f%% dT:%+5.2f",
                         st->abv_stream, st->dt_dt);
            } else {
                snprintf(line, sizeof(line), "Krep: --.-%% dT:%+5.2f", st->dt_dt);
            }
            lcd_print_line(2, line);

            if (st->stage == STAGE_ALARM) {
                snprintf(line, sizeof(line), "! %.18s", st->alarm_msg);
            } else {
                uint16_t watts = (st->power_pct * HEATER_MAX_WATTS) / 100;
                uint32_t mins = st->stage_elapsed_s / 60;
                snprintf(line, sizeof(line), "TEN:%3u%% %4uW %3lum",
                         st->power_pct, watts, (unsigned long)mins);
            }
            lcd_print_line(3, line);
        } else {
            snprintf(line, sizeof(line), "P:%5.1fmm (%6.1fhPa)",
                     st->pressure_mmhg, st->pressure_hpa);
            lcd_print_line(1, line);

            snprintf(line, sizeof(line), "Tstop:%4.1f° Off:%+4.2f",
                     st->cfg.temp_stop_max, st->cfg.wboil_offset);
            lcd_print_line(2, line);

            snprintf(line, sizeof(line), "dT:%3.1f/%3.1f Khv:%2.0f%%",
                     st->cfg.dt_warn_thresh, st->cfg.dt_stop_thresh, st->cfg.abv_tails_thresh);
            lcd_print_line(3, line);
        }
        return;
    }

    lcd_print_line(0, menu_editing ? "== REDAKTIROVANIE ==" : "==== NASTROYKI =====");

    char val_buf[24] = "";
    const char *item_name = "";

    switch (menu_idx) {
        case MENU_START_HEAT: {
            bool is_running = (st->stage != STAGE_STOP && st->stage != STAGE_ALARM);
            item_name = is_running ? "STOP (VYKL TEN)" : "START (NAGREV)";
            break;
        }
        case MENU_RESET_ALARM:
            item_name = "Sbros avarii:";
            if (st->has_checkpoint) {
                snprintf(val_buf, sizeof(val_buf), "-> %s", stage_lcd_name(st->saved_stage));
            } else {
                snprintf(val_buf, sizeof(val_buf), "-> STOP");
            }
            break;
        case MENU_EXIT:
            item_name = "Nazad na ekran";
            break;
        case MENU_STAGE:
            item_name = "Etap:";
            snprintf(val_buf, sizeof(val_buf), "%s", stage_lcd_name(st->stage));
            break;
        case MENU_POWER:
            item_name = "TEN:";
            snprintf(val_buf, sizeof(val_buf), "%u%%", st->power_pct);
            break;
        case MENU_TEST_MODE:
            item_name = "Test (lampochka):";
            snprintf(val_buf, sizeof(val_buf), "%s", st->test_mode ? "VKL" : "VYKL");
            break;
        case MENU_CAL_100C:
            item_name = "Kalibr. 100°C:";
            snprintf(val_buf, sizeof(val_buf), "[OK] (%+.2f)", st->cfg.wboil_offset);
            break;
        case MENU_ABV_TAILS:
            item_name = "Khvosty pri krep:";
            if (st->cfg.abv_tails_thresh > 0.0f) {
                snprintf(val_buf, sizeof(val_buf), "%.0f%%", st->cfg.abv_tails_thresh);
            } else {
                snprintf(val_buf, sizeof(val_buf), "VYKL");
            }
            break;
        case MENU_T_STOP:
            item_name = "Avto-stop T:";
            snprintf(val_buf, sizeof(val_buf), "%.1f°C", st->cfg.temp_stop_max);
            break;
        case MENU_DT_WARN:
            item_name = "Porog dT sbros:";
            snprintf(val_buf, sizeof(val_buf), "%.1f°/m", st->cfg.dt_warn_thresh);
            break;
        case MENU_DT_STOP:
            item_name = "Avariya dT stop:";
            snprintf(val_buf, sizeof(val_buf), "%.1f°/m", st->cfg.dt_stop_thresh);
            break;
        default:
            break;
    }

    snprintf(line, sizeof(line), "> %s", item_name);
    lcd_print_line(1, line);

    if (strlen(val_buf) > 0) {
        snprintf(line, sizeof(line), menu_editing ? "  [ %s ]" : "    %s", val_buf);
    } else {
        snprintf(line, sizeof(line), "  Nazhmite knopku");
    }
    lcd_print_line(2, line);
    lcd_print_line(3, "Dolgoe nazh. -> STOP");
}
