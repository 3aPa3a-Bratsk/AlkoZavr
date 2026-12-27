#include "nvs_storage.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"
#include <cstring>

static const char *TAG = "NVS";
static const char *NVS_NAMESPACE = "alkozavr";

void nvs_storage_reset_defaults(DistillerSettings *cfg) {
    cfg->wboil_offset     = 0.0f;
    cfg->dt_warn_thresh   = 1.5f;
    cfg->dt_stop_thresh   = 3.0f;
    cfg->power_step_drop  = 15;
    cfg->temp_stop_max    = 97.5f;
    cfg->abv_tails_thresh = 40.0f;
    cfg->heat_power       = 100;
    cfg->heads_power      = 35;
    cfg->body_power       = 50;
    cfg->tails_power      = 75;
}

void nvs_storage_init(DistillerSettings *cfg) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    nvs_storage_reset_defaults(cfg);

    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        size_t len = sizeof(DistillerSettings);
        if (nvs_get_blob(handle, "cfg", cfg, &len) == ESP_OK && len == sizeof(DistillerSettings)) {
            ESP_LOGI(TAG, "Уставки загружены из NVS (offset=%.2f, T_stop=%.1f, abv_tails=%.0f%%)",
                     cfg->wboil_offset, cfg->temp_stop_max, cfg->abv_tails_thresh);
        } else {
            ESP_LOGW(TAG, "В NVS нет актуальных уставок, применены заводские");
        }
        nvs_close(handle);
    }
}

void nvs_storage_save(const DistillerSettings *cfg) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Ошибка открытия NVS для записи: %s", esp_err_to_name(err));
        return;
    }
    err = nvs_set_blob(handle, "cfg", cfg, sizeof(DistillerSettings));
    if (err == ESP_OK) {
        nvs_commit(handle);
        ESP_LOGI(TAG, "Уставки сохранены в NVS");
    }
    nvs_close(handle);
}

bool nvs_checkpoint_load(ProcessCheckpoint *ckpt) {
    memset(ckpt, 0, sizeof(ProcessCheckpoint));
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return false;
    }
    size_t len = sizeof(ProcessCheckpoint);
    esp_err_t err = nvs_get_blob(handle, "ckpt", ckpt, &len);
    nvs_close(handle);

    if (err == ESP_OK && len == sizeof(ProcessCheckpoint) &&
        ckpt->valid == 1 &&
        ckpt->stage >= STAGE_HEAT && ckpt->stage <= STAGE_TAILS) {
        return true;
    }
    memset(ckpt, 0, sizeof(ProcessCheckpoint));
    return false;
}

void nvs_checkpoint_save(const ProcessCheckpoint *ckpt) {
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }
    if (nvs_set_blob(handle, "ckpt", ckpt, sizeof(ProcessCheckpoint)) == ESP_OK) {
        nvs_commit(handle);
    }
    nvs_close(handle);
}

void nvs_checkpoint_clear(void) {
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }
    nvs_erase_key(handle, "ckpt");
    nvs_commit(handle);
    nvs_close(handle);
}
