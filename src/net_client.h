#pragma once

#include "state.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

void net_client_init(SystemState *st, SemaphoreHandle_t state_mutex);
void net_client_send_telemetry(SystemState *st, SemaphoreHandle_t state_mutex);
