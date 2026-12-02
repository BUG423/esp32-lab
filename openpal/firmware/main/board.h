#pragma once
#include "esp_err.h"
#include <stdbool.h>
esp_err_t board_init(void);
bool board_ptt_pressed(void);
void board_set_led(bool on);
