#pragma once

#include <stdint.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"

// ==================== СЕТЕВЫЕ НАСТРОЙКИ ====================
#define WIFI_HOME_SSID       "Z-2.4G"
#define WIFI_HOME_PASS       "Vfnhbrc666@"

#define WIFI_WORK_SSID       "Plasma"
#define WIFI_WORK_PASS       "Plasma2026$"

// Убери пробелы перед сборкой (без завершающего слеша в конце):
#define API_TELEMETRY_URL    "https://alco.bratsk-service.ru/api/telemetry"
#define API_TOKEN            "ef9a3aa5f53afc4c1de1d2ad042aefe60838fbe40a958f73fd72f24cf879f92c"

// NTP и часовой пояс (Братск / Иркутск = UTC+8)
#define NTP_SERVER_1         "pool.ntp.org"
#define NTP_SERVER_2         "ru.pool.ntp.org"
#define TZ_INFO              "IRKT-8"

// ==================== РАСПИНОВКА ЖЕЛЕЗА ====================
// ТЭН 3 кВт через SSR-40DA (ШИМ период 2000 мс)
#define PIN_SSR_HEATER       GPIO_NUM_19
#define HEATER_MAX_WATTS     3000
#define HEATER_PWM_PERIOD_MS 2000

// DS18B20 в первом сухопарнике (1-Wire)
#define PIN_DS18B20          GPIO_NUM_25

// HY-611 (BMP280 / BME280) на I2C_NUM_0
#define I2C_BMP_PORT         I2C_NUM_0
#define PIN_BMP_SDA          GPIO_NUM_21
#define PIN_BMP_SCL          GPIO_NUM_22
#define BMP280_I2C_ADDR      0x76
#define BMP_FREQ_HZ          50000

// Дисплей LCD 2004 (PCF8574, Map 0) на I2C_NUM_1
#define I2C_LCD_PORT         I2C_NUM_1
#define PIN_LCD_SDA          GPIO_NUM_27
#define PIN_LCD_SCL          GPIO_NUM_26
#define LCD2004_I2C_ADDR     0x27
#define LCD_FREQ_HZ          50000

// Энкодер EC11 (SW на GPIO 35 требует подтяжки к 3.3V на плате модуля или резистором 10 кОм)
#define PIN_ENC_CLK          GPIO_NUM_32
#define PIN_ENC_DT           GPIO_NUM_33
#define PIN_ENC_SW           GPIO_NUM_35
#define PIN_BUZZER           GPIO_NUM_23

// ==================== ИНТЕРВАЛЫ ====================
#define SENSOR_POLL_MS       1000
#define TELEMETRY_SEND_MS    3000
#define LCD_REFRESH_MS       250
