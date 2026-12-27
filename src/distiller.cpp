#include "distiller.h"
#include "controls.h"
#include "nvs_storage.h"
#include "esp_log.h"
#include <cstdio>

static const char *TAG = "DISTILLER";

#define DT_HISTORY_LEN 16
static float temp_hist[DT_HISTORY_LEN];
static uint32_t time_hist_ms[DT_HISTORY_LEN];
static uint8_t hist_count = 0;
static uint8_t hist_idx = 0;
static uint32_t uptime_ms = 0;

static bool preheat_reduced = false;
static uint32_t last_dt_drop_ms = 0;
static uint32_t last_ckpt_save_ms = 0;
static uint32_t resume_grace_s = 0;
static bool boot_restore_pending = false;

struct VaporPoint {
    float temp;
    float abv;
};

static const VaporPoint vapor_table[] = {
    {78.15f, 96.6f},
    {78.40f, 94.0f},
    {79.00f, 89.5f},
    {80.00f, 84.5f},
    {81.00f, 80.5f},
    {82.00f, 77.0f},
    {83.00f, 73.5f},
    {84.00f, 70.0f},
    {85.00f, 66.5f},
    {86.00f, 62.5f},
    {87.00f, 58.5f},
    {88.00f, 54.5f},
    {89.00f, 50.0f},
    {90.00f, 45.5f},
    {91.00f, 41.0f},
    {92.00f, 36.5f},
    {93.00f, 32.0f},
    {94.00f, 27.5f},
    {95.00f, 22.5f},
    {96.00f, 18.0f},
    {97.00f, 13.0f},
    {98.00f,  8.5f},
    {99.00f,  4.0f},
    {100.00f, 0.0f}
};

static float calc_abv_from_temp(float t_norm) {
    if (t_norm < 77.5f) return -1.0f;
    if (t_norm <= vapor_table[0].temp) return vapor_table[0].abv;

    constexpr size_t N = sizeof(vapor_table) / sizeof(vapor_table[0]);
    if (t_norm >= vapor_table[N - 1].temp) return 0.0f;

    for (size_t i = 0; i < N - 1; i++) {
        if (t_norm >= vapor_table[i].temp && t_norm <= vapor_table[i + 1].temp) {
            float span = vapor_table[i + 1].temp - vapor_table[i].temp;
            float frac = (t_norm - vapor_table[i].temp) / span;
            return vapor_table[i].abv + frac * (vapor_table[i + 1].abv - vapor_table[i].abv);
        }
    }
    return 0.0f;
}

static void save_active_checkpoint(SystemState *st) {
    if (st->stage < STAGE_HEAT || st->stage > STAGE_TAILS) return;

    ProcessCheckpoint ckpt = {};
    ckpt.valid           = 1;
    ckpt.stage           = (uint8_t)st->stage;
    ckpt.power_pct       = st->power_pct;
    ckpt.preheat_reduced = preheat_reduced ? 1 : 0;
    ckpt.stage_elapsed_s = st->stage_elapsed_s;
    nvs_checkpoint_save(&ckpt);

    st->has_checkpoint = true;
    st->saved_stage    = st->stage;
    last_ckpt_save_ms  = uptime_ms;
}

const char* stage_to_str(ProcessStage st) {
    switch (st) {
        case STAGE_STOP:  return "STOP";
        case STAGE_HEAT:  return "HEAT";
        case STAGE_HEADS: return "HEADS";
        case STAGE_BODY:  return "BODY";
        case STAGE_TAILS: return "TAILS";
        case STAGE_ALARM: return "ALARM";
        default:          return "UNKNOWN";
    }
}

void distiller_init(SystemState *st) {
    st->stage = STAGE_STOP;
    st->alarm = ALARM_NONE;
    st->alarm_msg[0] = '\0';
    st->power_pct = 0;
    st->stage_elapsed_s = 0;
    st->power_restored = false;
    st->test_mode = false;
    st->sim_temp = 23.0f;
    st->abv_stream = -1.0f;
    st->dt_dt = 0.0f;
    hist_count = 0;
    hist_idx = 0;
    uptime_ms = 0;
    resume_grace_s = 0;

    ProcessCheckpoint ckpt = {};
    if (nvs_checkpoint_load(&ckpt)) {
        st->has_checkpoint = true;
        st->saved_stage    = (ProcessStage)ckpt.stage;
        boot_restore_pending = true;
        ESP_LOGW(TAG, "Найден снимок NVS (пропадание 220В): этап=%s, ТЭН=%u%%, время=%lus",
                 stage_to_str(st->saved_stage), ckpt.power_pct,
                 (unsigned long)ckpt.stage_elapsed_s);
    } else {
        st->has_checkpoint = false;
        st->saved_stage    = STAGE_STOP;
        boot_restore_pending = false;
    }
}

void distiller_set_stage(SystemState *st, ProcessStage new_stage) {
    if (st->stage == new_stage && new_stage != STAGE_STOP) return;

    boot_restore_pending = false;
    st->stage = new_stage;
    st->stage_elapsed_s = 0;
    st->alarm = ALARM_NONE;
    st->alarm_msg[0] = '\0';
    preheat_reduced = false;
    hist_count = 0;
    hist_idx = 0;
    last_dt_drop_ms = uptime_ms;
    resume_grace_s = 0;

    switch (new_stage) {
        case STAGE_STOP:
        case STAGE_ALARM:
            st->power_pct = 0;
            break;
        case STAGE_HEAT:
            st->power_pct = st->cfg.heat_power;
            break;
        case STAGE_HEADS:
            st->power_pct = st->cfg.heads_power;
            break;
        case STAGE_BODY:
            st->power_pct = st->cfg.body_power;
            break;
        case STAGE_TAILS:
            st->power_pct = st->cfg.tails_power;
            break;
    }

    if (new_stage == STAGE_STOP) {
        nvs_checkpoint_clear();
        st->has_checkpoint = false;
        st->saved_stage    = STAGE_STOP;
    } else if (new_stage >= STAGE_HEAT && new_stage <= STAGE_TAILS) {
        save_active_checkpoint(st);
    }

    controls_set_heater_power(st->power_pct);
    ESP_LOGI(TAG, "Переход на этап: %s (ТЭН=%u%%)", stage_to_str(new_stage), st->power_pct);
}

void distiller_calibrate_100c(SystemState *st) {
    if (!st->ds18b20_ok || st->temp_raw < 85.0f) {
        ESP_LOGW(TAG, "Калибровка 100°C отклонена: температура вне диапазона кипения");
        return;
    }
    float p_corr = (st->pressure_mmhg - 760.0f) * 0.037f;
    st->cfg.wboil_offset = 100.0f - (st->temp_raw - p_corr);
    nvs_storage_save(&st->cfg);
    buzzer_beep(120);
    ESP_LOGI(TAG, "Калибровка 100°C выполнена: wboil_offset = %+.3f", st->cfg.wboil_offset);
}

bool distiller_resume_from_alarm(SystemState *st) {
    boot_restore_pending = false;

    if (!st->ds18b20_ok) {
        ESP_LOGW(TAG, "Возврат отклонён: датчик DS18B20 не отвечает");
        buzzer_alarm_pattern();
        return false;
    }
    if (st->temp_norm >= st->cfg.temp_stop_max) {
        ESP_LOGW(TAG, "Возврат отклонён: T=%.1f >= T_stop=%.1f",
                 st->temp_norm, st->cfg.temp_stop_max);
        distiller_set_stage(st, STAGE_STOP);
        return false;
    }

    ProcessCheckpoint ckpt = {};
    if (!nvs_checkpoint_load(&ckpt)) {
        st->stage = STAGE_STOP;
        st->alarm = ALARM_NONE;
        st->alarm_msg[0] = '\0';
        st->has_checkpoint = false;
        return false;
    }

    uint8_t restored_power = ckpt.power_pct;
    if (st->alarm == ALARM_DT_CRITICAL) {
        int reduced = (int)restored_power - (int)st->cfg.power_step_drop;
        restored_power = (uint8_t)(reduced < 10 ? 10 : reduced);
    }

    st->stage           = (ProcessStage)ckpt.stage;
    st->power_pct       = restored_power;
    st->stage_elapsed_s = ckpt.stage_elapsed_s;
    preheat_reduced     = (ckpt.preheat_reduced != 0);
    st->alarm           = ALARM_NONE;
    st->alarm_msg[0]    = '\0';

    hist_count      = 0;
    hist_idx        = 0;
    last_dt_drop_ms = uptime_ms;
    resume_grace_s  = 60;

    controls_set_heater_power(st->power_pct);
    save_active_checkpoint(st);
    buzzer_beep(120);
    ESP_LOGI(TAG, "Восстановлен этап %s: ТЭН=%u%%, время=%lus",
             stage_to_str(st->stage), st->power_pct,
             (unsigned long)st->stage_elapsed_s);
    return true;
}

static void trigger_alarm(SystemState *st, AlarmCode code, const char *msg) {
    if (st->stage >= STAGE_HEAT && st->stage <= STAGE_TAILS) {
        save_active_checkpoint(st);
    }
    st->stage = STAGE_ALARM;
    st->alarm = code;
    st->power_pct = 0;
    snprintf(st->alarm_msg, sizeof(st->alarm_msg), "%s", msg);
    controls_set_heater_power(0);
    ESP_LOGE(TAG, "АВАРИЯ [%d]: %s (снимок сохранён в NVS)", (int)code, msg);
    buzzer_alarm_pattern();
}

void distiller_step(SystemState *st, float dt_seconds) {
    uint32_t dt_ms = (uint32_t)(dt_seconds * 1000.0f);
    uptime_ms += dt_ms;

    // Расчёт приведённой температуры при наличии сигнала DS18B20
    if (st->ds18b20_ok) {
        float p_corr = (st->pressure_mmhg - 760.0f) * 0.037f;
        st->temp_norm = st->temp_raw - p_corr + st->cfg.wboil_offset;
        st->abv_stream = calc_abv_from_temp(st->temp_norm);
    }

    // Авто-восстановление после пропадания 220 В в первые 10 секунд после старта
    if (boot_restore_pending) {
        if (st->ds18b20_ok) {
            if (distiller_resume_from_alarm(st)) {
                st->power_restored = true;
                ESP_LOGI(TAG, "Авто-возврат после пропадания 220В выполнен (%s)",
                         stage_to_str(st->stage));
            }
        } else if (uptime_ms >= 10000) {
            boot_restore_pending = false;
            ESP_LOGW(TAG, "Авто-возврат после 220В отложен: DS18B20 не ответил за 10с");
        }
    }

    static uint8_t sensor_alarm_cnt = 0;
    if (!st->ds18b20_ok) {
        if (st->stage != STAGE_STOP && st->stage != STAGE_ALARM) {
            sensor_alarm_cnt++;
            if (sensor_alarm_cnt >= 2) {
                sensor_alarm_cnt = 0;
                trigger_alarm(st, ALARM_SENSOR_FAIL, "Otkaz DS18B20!");
            }
        }
        controls_set_heater_power(0);
        return;
    }
    sensor_alarm_cnt = 0;

    temp_hist[hist_idx] = st->temp_norm;
    time_hist_ms[hist_idx] = uptime_ms;
    hist_idx = (hist_idx + 1) % DT_HISTORY_LEN;
    if (hist_count < DT_HISTORY_LEN) hist_count++;

    if (hist_count >= 5) {
        uint8_t oldest = (hist_idx + DT_HISTORY_LEN - hist_count) % DT_HISTORY_LEN;
        uint32_t elapsed_ms = uptime_ms - time_hist_ms[oldest];
        if (elapsed_ms >= 3000) {
            float d_temp = st->temp_norm - temp_hist[oldest];
            st->dt_dt = (d_temp / (float)elapsed_ms) * 60000.0f;
        }
    }

    if (st->stage == STAGE_STOP || st->stage == STAGE_ALARM) {
        st->power_pct = 0;
        controls_set_heater_power(0);
        return;
    }

    static float sec_accum = 0.0f;
    sec_accum += dt_seconds;
    if (sec_accum >= 1.0f) {
        uint32_t add = (uint32_t)sec_accum;
        st->stage_elapsed_s += add;
        sec_accum -= (float)add;
        if (resume_grace_s > 0) {
            resume_grace_s = (add >= resume_grace_s) ? 0 : (resume_grace_s - add);
        }
    }

    // Периодическое сохранение снимка в NVS раз в 60 секунд
    if ((uptime_ms - last_ckpt_save_ms) >= 60000) {
        save_active_checkpoint(st);
    }

    // Авто-переход ТЕЛО -> ХВОСТЫ по падению крепости в струе ниже abv_tails_thresh
    static uint8_t tails_confirm_cnt = 0;
    if (st->stage == STAGE_BODY && st->cfg.abv_tails_thresh > 0.0f && st->abv_stream >= 0.0f) {
        if (st->abv_stream <= st->cfg.abv_tails_thresh) {
            tails_confirm_cnt++;
            if (tails_confirm_cnt >= 3) {
                tails_confirm_cnt = 0;
                ESP_LOGI(TAG, "Крепость %.1f%% <= %.1f%% -> авто-переход ТЕЛО -> ХВОСТЫ",
                         st->abv_stream, st->cfg.abv_tails_thresh);
                distiller_set_stage(st, STAGE_TAILS);
                buzzer_beep(300);
                return;
            }
        } else {
            tails_confirm_cnt = 0;
        }
    } else {
        tails_confirm_cnt = 0;
    }

    // Штатный авто-стоп по достижении конечной температуры T_stop
    if (st->temp_norm >= st->cfg.temp_stop_max) {
        ESP_LOGI(TAG, "Достигнута T_stop (%.2f >= %.2f) -> штатный СТОП",
                 st->temp_norm, st->cfg.temp_stop_max);
        distiller_set_stage(st, STAGE_STOP);
        buzzer_beep(500);
        return;
    }

    // Раннее снижение мощности разгона с учётом инерции гильзы (~1 мин)
    if (st->stage == STAGE_HEAT && !preheat_reduced && st->temp_norm >= 55.0f) {
        preheat_reduced = true;
        if (st->power_pct > st->cfg.body_power) {
            st->power_pct = st->cfg.body_power;
            save_active_checkpoint(st);
            buzzer_beep(80);
            ESP_LOGI(TAG, "Приход пара (%.1f°C): мощность разгона снижена до %u%%",
                     st->temp_norm, st->power_pct);
        }
    }

    // Защита по скорости роста температуры dT/dt (только на этапах отбора после 60 с)
    bool is_run_stage = (st->stage == STAGE_HEADS ||
                         st->stage == STAGE_BODY  ||
                         st->stage == STAGE_TAILS);

    if (is_run_stage && st->stage_elapsed_s >= 60 &&
        resume_grace_s == 0 && st->temp_norm > 65.0f) {
        if (st->dt_dt >= st->cfg.dt_stop_thresh) {
            trigger_alarm(st, ALARM_DT_CRITICAL, "Kriticheskiy dT/dt!");
            return;
        }
        if (st->dt_dt >= st->cfg.dt_warn_thresh &&
            (uptime_ms - last_dt_drop_ms) > 15000) {
            last_dt_drop_ms = uptime_ms;
            int new_p = (int)st->power_pct - (int)st->cfg.power_step_drop;
            if (new_p < 10) new_p = 10;
            st->power_pct = (uint8_t)new_p;
            save_active_checkpoint(st);
            buzzer_beep(60);
            ESP_LOGW(TAG, "Высокий dT/dt (%.2f): сброс мощности до %u%%", st->dt_dt, st->power_pct);
        }
    }

    controls_set_heater_power(st->power_pct);
}
