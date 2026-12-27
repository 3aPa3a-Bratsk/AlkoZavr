#pragma once

#include "state.h"

void sensors_init(void);
void sensors_update(SystemState *st, float dt_seconds);
