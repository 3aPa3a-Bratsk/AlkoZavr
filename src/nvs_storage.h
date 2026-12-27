#pragma once

#include "state.h"

void nvs_storage_init(DistillerSettings *cfg);
void nvs_storage_save(const DistillerSettings *cfg);
void nvs_storage_reset_defaults(DistillerSettings *cfg);

bool nvs_checkpoint_load(ProcessCheckpoint *ckpt);
void nvs_checkpoint_save(const ProcessCheckpoint *ckpt);
void nvs_checkpoint_clear(void);
