#include "net_client.h"
#include "config.h"
#include "distiller.h"
#include "nvs_storage.h"
#include "controls.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_sntp.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_ota_ops.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <ctime>

static const char *TAG = "NET";
static SystemState *g_state = nullptr;
static SemaphoreHandle_t g_mutex = nullptr;
static char rx_buffer[2048];
static int rx_len = 0;

static char ota_target_url[256] = "";
static volatile bool ota_in_progress = false;

struct WifiAp {
    const char *ssid;
    const char *pass;
};

static const WifiAp wifi_list[] = {
    { WIFI_HOME_SSID, WIFI_HOME_PASS },
    { WIFI_WORK_SSID, WIFI_WORK_PASS }
};
static constexpr size_t WIFI_LIST_COUNT = sizeof(wifi_list) / sizeof(wifi_list[0]);

static size_t current_ap_idx = 0;
static uint8_t retry_count = 0;

static void wifi_connect_current(void) {
    wifi_config_t wifi_cfg = {};
    strncpy((char *)wifi_cfg.sta.ssid, wifi_list[current_ap_idx].ssid, sizeof(wifi_cfg.sta.ssid));
    strncpy((char *)wifi_cfg.sta.password, wifi_list[current_ap_idx].pass, sizeof(wifi_cfg.sta.password));
    wifi_cfg.sta.threshold.authmode = (strlen(wifi_list[current_ap_idx].pass) == 0)
        ? WIFI_AUTH_OPEN
        : WIFI_AUTH_WPA_WPA2_PSK;
    wifi_cfg.sta.pmf_cfg.capable = true;
    wifi_cfg.sta.pmf_cfg.required = false;

    ESP_LOGI(TAG, "Подключение к Wi-Fi [%u/%u]: %s",
             (unsigned)(current_ap_idx + 1), (unsigned)WIFI_LIST_COUNT,
             wifi_list[current_ap_idx].ssid);

    esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg);
    esp_wifi_connect();
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data) {
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        wifi_connect_current();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (g_state && xSemaphoreTake(g_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
            g_state->wifi_connected = false;
            g_state->server_online = false;
            xSemaphoreGive(g_mutex);
        }

        retry_count++;
        if (retry_count >= 2) {
            retry_count = 0;
            current_ap_idx = (current_ap_idx + 1) % WIFI_LIST_COUNT;
        }
        wifi_connect_current();
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        retry_count = 0;
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "Wi-Fi (%s) подключен, IP: " IPSTR,
                 wifi_list[current_ap_idx].ssid, IP2STR(&event->ip_info.ip));
        if (g_state && xSemaphoreTake(g_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
            g_state->wifi_connected = true;
            xSemaphoreGive(g_mutex);
        }
    }
}

static void sntp_sync_cb(struct timeval *tv) {
    ESP_LOGI(TAG, "Время синхронизировано по NTP (Asia/Irkutsk)");
    if (g_state && xSemaphoreTake(g_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        g_state->ntp_synced = true;
        xSemaphoreGive(g_mutex);
    }
}

void net_client_init(SystemState *st, SemaphoreHandle_t state_mutex) {
    g_state = st;
    g_mutex = state_mutex;

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, nullptr, nullptr));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, nullptr, nullptr));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    setenv("TZ", TZ_INFO, 1);
    tzset();
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, NTP_SERVER_1);
    esp_sntp_setservername(1, NTP_SERVER_2);
    sntp_set_time_sync_notification_cb(sntp_sync_cb);
    esp_sntp_init();
}

static void ota_update_task(void *arg) {
    ESP_LOGW(TAG, "Старт OTA-обновления: %s", ota_target_url);

    // На время прошивки гарантированно выключаем ТЭН
    controls_set_heater_power(0);

    esp_http_client_config_t http_cfg = {};
    http_cfg.url = ota_target_url;
    http_cfg.timeout_ms = 15000;
    http_cfg.crt_bundle_attach = esp_crt_bundle_attach;
    http_cfg.keep_alive_enable = true;

    esp_https_ota_config_t ota_cfg = {};
    ota_cfg.http_config = &http_cfg;

    esp_err_t ret = esp_https_ota(&ota_cfg);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "OTA успешно записано, перезагрузка...");
        buzzer_beep(150);
        vTaskDelay(pdMS_TO_TICKS(300));
        esp_restart();
    } else {
        ESP_LOGE(TAG, "Ошибка OTA: %s", esp_err_to_name(ret));
        buzzer_alarm_pattern();
        ota_in_progress = false;
    }

    vTaskDelete(nullptr);
}

static const char* json_find_val(const char *json, const char *key) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return nullptr;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return nullptr;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

static bool json_get_float(const char *json, const char *key, float *out) {
    const char *p = json_find_val(json, key);
    if (!p) return false;
    char *end = nullptr;
    float val = strtof(p, &end);
    if (end == p) return false;
    *out = val;
    return true;
}

static bool json_get_int(const char *json, const char *key, int *out) {
    const char *p = json_find_val(json, key);
    if (!p) return false;
    char *end = nullptr;
    long val = strtol(p, &end, 10);
    if (end == p) return false;
    *out = (int)val;
    return true;
}

static bool json_get_bool(const char *json, const char *key, bool *out) {
    const char *p = json_find_val(json, key);
    if (!p) return false;
    if (strncmp(p, "true", 4) == 0) {
        *out = true;
        return true;
    }
    if (strncmp(p, "false", 5) == 0) {
        *out = false;
        return true;
    }
    return false;
}

static bool json_get_str(const char *json, const char *key, char *out, size_t max_len) {
    const char *p = json_find_val(json, key);
    if (!p || *p != '"') return false;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i < max_len - 1) {
        out[i++] = *p++;
    }
    out[i] = '\0';
    return (*p == '"');
}

static void apply_server_commands(SystemState *st, const char *json_str) {
    if (!json_str || json_str[0] == '\0') return;

    int iv = 0;
    float fv = 0.0f;
    bool bv = false;
    char sv[256];
    bool cfg_changed = false;

    if (json_get_int(json_str, "set_stage", &iv) && iv >= 0 && iv <= 4) {
        distiller_set_stage(st, (ProcessStage)iv);
        buzzer_beep(40);
        ESP_LOGI(TAG, "Команда с веба: set_stage = %d", iv);
    }

    if (json_get_int(json_str, "set_power", &iv)) {
        if (iv < 0) iv = 0;
        if (iv > 100) iv = 100;
        st->power_pct = (uint8_t)iv;
        controls_set_heater_power(st->power_pct);
        ESP_LOGI(TAG, "Команда с веба: set_power = %d%%", iv);
    }

    if (json_get_float(json_str, "set_wboil", &fv)) {
        st->cfg.wboil_offset = fv;
        cfg_changed = true;
        ESP_LOGI(TAG, "Команда с веба: set_wboil = %+.3f", fv);
    }

    if (json_get_bool(json_str, "cal_100c", &bv) && bv) {
        distiller_calibrate_100c(st);
    }

    if (json_get_bool(json_str, "reset_alarm", &bv) && bv) {
        if (st->has_checkpoint && distiller_resume_from_alarm(st)) {
            ESP_LOGI(TAG, "Команда с веба: reset_alarm -> возврат в %s",
                     stage_to_str(st->stage));
        } else {
            distiller_set_stage(st, STAGE_STOP);
            ESP_LOGI(TAG, "Команда с веба: reset_alarm -> STOP");
        }
    }

    if (json_get_bool(json_str, "set_test_mode", &bv)) {
        st->test_mode = bv;
        if (st->test_mode) st->sim_temp = 24.0f;
        ESP_LOGI(TAG, "Команда с веба: set_test_mode = %d", (int)st->test_mode);
    }

    if (json_get_float(json_str, "set_abv_tails", &fv)) {
        st->cfg.abv_tails_thresh = fv;
        cfg_changed = true;
    }

    if (json_get_float(json_str, "set_dt_warn", &fv)) {
        st->cfg.dt_warn_thresh = fv;
        cfg_changed = true;
    }

    if (json_get_float(json_str, "set_dt_crit", &fv)) {
        st->cfg.dt_stop_thresh = fv;
        cfg_changed = true;
    }

    if (json_get_int(json_str, "set_power_drop", &iv)) {
        st->cfg.power_step_drop = (uint8_t)iv;
        cfg_changed = true;
    }

    if (json_get_float(json_str, "set_temp_stop", &fv)) {
        st->cfg.temp_stop_max = fv;
        cfg_changed = true;
    }

    if (json_get_str(json_str, "ota_url", sv, sizeof(sv)) && !ota_in_progress) {
        if (strlen(sv) > 8) {
            strncpy(ota_target_url, sv, sizeof(ota_target_url) - 1);
            ota_target_url[sizeof(ota_target_url) - 1] = '\0';
            ota_in_progress = true;
            xTaskCreatePinnedToCore(ota_update_task, "ota_task", 10240, nullptr, 5, nullptr, 0);
        }
    }

    if (cfg_changed) {
        nvs_storage_save(&st->cfg);
        buzzer_beep(50);
    }
}

static esp_err_t http_event_handler(esp_http_client_event_t *evt) {
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data_len > 0) {
        int space = (int)sizeof(rx_buffer) - 1 - rx_len;
        if (space > 0) {
            int copy_len = (evt->data_len < space) ? evt->data_len : space;
            memcpy(rx_buffer + rx_len, evt->data, copy_len);
            rx_len += copy_len;
            rx_buffer[rx_len] = '\0';
        }
    }
    return ESP_OK;
}

void net_client_send_telemetry(SystemState *st, SemaphoreHandle_t state_mutex) {
    static uint32_t ok_counter = 0;
    static bool first_boot_sent = false;

    if (ota_in_progress) return;

    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip_info = {};
    bool has_ip = (netif && esp_netif_get_ip_info(netif, &ip_info) == ESP_OK && ip_info.ip.addr != 0);

    SystemState snap;
    if (xSemaphoreTake(state_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        ESP_LOGW(TAG, "Телеметрия пропущена: занят мьютекс состояния");
        return;
    }
    st->wifi_connected = has_ip;
    if (!has_ip) {
        st->server_online = false;
        xSemaphoreGive(state_mutex);
        ESP_LOGW(TAG, "Телеметрия пропущена: нет IP-адреса Wi-Fi");
        return;
    }
    snap = *st;
    xSemaphoreGive(state_mutex);

    char payload[512];
    int payload_len = snprintf(
        payload, sizeof(payload),
        "{\"boot\":%s,\"power_restored\":%s,\"stage\":%d,\"power\":%d,"
        "\"temp_raw\":%.2f,\"temp_corr\":%.2f,\"pressure\":%.2f,\"bmp_temp\":%.2f,"
        "\"alcohol\":%.2f,\"dt_min\":%.2f,\"wboil\":%.3f,\"stage_sec\":%lu,"
        "\"ds_ok\":%s,\"bmp_ok\":%s,\"abv_tails\":%.1f,\"dt_warn\":%.2f,"
        "\"dt_crit\":%.2f,\"power_drop\":%d,\"temp_stop\":%.2f,\"test_mode\":%s}",
        (!first_boot_sent) ? "true" : "false",
        snap.power_restored ? "true" : "false",
        (int)snap.stage,
        (int)snap.power_pct,
        snap.temp_raw,
        snap.temp_norm,
        snap.pressure_mmhg,
        snap.bmp_temp,
        snap.abv_stream > 0.0f ? snap.abv_stream : 0.0f,
        snap.dt_dt,
        snap.cfg.wboil_offset,
        (unsigned long)snap.stage_elapsed_s,
        snap.ds18b20_ok ? "true" : "false",
        snap.bmp280_ok ? "true" : "false",
        snap.cfg.abv_tails_thresh,
        snap.cfg.dt_warn_thresh,
        snap.cfg.dt_stop_thresh,
        (int)snap.cfg.power_step_drop,
        snap.cfg.temp_stop_max,
        snap.test_mode ? "true" : "false"
    );
    if (payload_len <= 0 || payload_len >= (int)sizeof(payload)) return;

    rx_len = 0;
    rx_buffer[0] = '\0';

    esp_http_client_config_t http_cfg = {};
    http_cfg.url = API_TELEMETRY_URL;
    http_cfg.method = HTTP_METHOD_POST;
    http_cfg.timeout_ms = 4000;
    http_cfg.keep_alive_enable = false;
    http_cfg.event_handler = http_event_handler;
    http_cfg.crt_bundle_attach = esp_crt_bundle_attach;

    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "X-Api-Token", API_TOKEN);
    esp_http_client_set_header(client, "Connection", "close");
    esp_http_client_set_post_field(client, payload, payload_len);

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (xSemaphoreTake(state_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
        if (err == ESP_OK && status == 200) {
            st->server_online = true;
            first_boot_sent = true;
            st->power_restored = false;
            ok_counter++;
            if (ok_counter == 1 || (ok_counter % 5) == 0) {
                ESP_LOGI(TAG, "Телеметрия принята сервером [HTTP 200, пакет #%lu]",
                         (unsigned long)ok_counter);
            }
            if (rx_len > 0) {
                apply_server_commands(st, rx_buffer);
            }
        } else {
            st->server_online = false;
            ESP_LOGW(TAG, "Ошибка отправки телеметрии: err=%s, HTTP=%d",
                     esp_err_to_name(err), status);
        }
        xSemaphoreGive(state_mutex);
    }
}
