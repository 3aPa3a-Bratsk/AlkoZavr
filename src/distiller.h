#pragma once

#include "state.h"

void distiller_init(SystemState *st);
void distiller_step(SystemState *st, float dt_seconds);
void distiller_set_stage(SystemState *st, ProcessStage new_stage);
void distiller_calibrate_100c(SystemState *st);
bool distiller_resume_from_alarm(SystemState *st);
