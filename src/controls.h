#pragma once

#include <stdint.h>
#include <stdbool.h>

void controls_init(void);
void controls_set_heater_power(uint8_t power_pct);
void controls_poll_encoder(int *out_delta, bool *out_short_click, bool *out_long_click);
void buzzer_beep(uint16_t duration_ms);
void buzzer_alarm_pattern(void);
