#pragma once

#include <stdint.h>
#include <stdbool.h>

enum ProcessStage : uint8_t {
    STAGE_STOP   = 0,
    STAGE_HEAT   = 1,
    STAGE_HEADS  = 2,
    STAGE_BODY   = 3,
    STAGE_TAILS  = 4,
    STAGE_ALARM  = 5
};

enum AlarmCode : uint8_t {
    ALARM_NONE        = 0,
    ALARM_DT_CRITICAL = 1,
    ALARM_TEMP_MAX    = 2,
    ALARM_SENSOR_FAIL = 3
};

struct DistillerSettings {
    float wboil_offset;       // Поправка кипения воды (°C), калибровка 100°C
    float dt_warn_thresh;     // Порог снижения мощности по dT/dt (°C/мин), по умолч. 1.5
    float dt_stop_thresh;     // Аварийный стоп по dT/dt (°C/мин), по умолч. 3.0
    uint8_t power_step_drop;  // Шаг сброса мощности при предупреждении dT/dt (%), по умолч. 15
    float temp_stop_max;      // Авто-стоп по приведённой T (°C), по умолч. 97.5
    float abv_tails_thresh;   // Авто-переход ТЕЛО -> ХВОСТЫ (% об.), 0 = выкл
    uint8_t heat_power;       // Мощность разгона (%), по умолч. 100
    uint8_t heads_power;      // Мощность отбора голов (%), по умолч. 35
    uint8_t body_power;       // Мощность отбора тела (%), по умолч. 50
    uint8_t tails_power;      // Мощность отбора хвостов (%), по умолч. 75
};

struct ProcessCheckpoint {
    uint8_t valid;            // 1 = есть сохранённый рабочий этап
    uint8_t stage;            // STAGE_HEAT .. STAGE_TAILS
    uint8_t power_pct;        // Рабочая мощность на момент сохранения
    uint8_t preheat_reduced;  // 1 = порог снижения разгона (55°C) уже пройден
    uint32_t stage_elapsed_s; // Прошедшее время этапа (сек)
};

struct SystemState {
    // Датчики
    float temp_raw;           // Сырая температура DS18B20 (°C)
    float temp_norm;          // Приведённая температура с учётом давления и wboil_offset (°C)
    float pressure_hpa;       // Давление гПа
    float pressure_mmhg;      // Давление мм рт. ст.
    float bmp_temp;           // Температура воздуха с BMP280/BME280 (°C)
    bool ds18b20_ok;
    bool bmp280_ok;

    // Расчётные параметры
    float abv_stream;         // Крепость в струе (% об.), -1.0 если ниже порога испарения
    float dt_dt;              // Скорость изменения температуры (°C/мин)

    // Управление и восстановление
    ProcessStage stage;
    AlarmCode alarm;
    char alarm_msg[64];
    uint8_t power_pct;        // Текущая мощность ТЭНа (0..100%)
    uint32_t stage_elapsed_s; // Время текущего этапа (сек)
    bool has_checkpoint;      // Доступно восстановление рабочего этапа
    ProcessStage saved_stage; // Этап, в который вернёмся после сброса аварии / 220В
    bool power_restored;      // Флаг для уведомления сервера о возврате после 220В

    // Тестовый режим (симуляция нагрева для лампочки на столе)
    bool test_mode;
    float sim_temp;

    // Сеть и время
    bool wifi_connected;
    bool server_online;
    bool ntp_synced;

    // Настройки
    DistillerSettings cfg;
};

const char* stage_to_str(ProcessStage st);
