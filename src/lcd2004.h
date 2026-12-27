#pragma once

#include "state.h"

void lcd_init(void);
void lcd_update(SystemState *st);
void lcd_handle_encoder(SystemState *st, int delta, bool short_click, bool long_click);
