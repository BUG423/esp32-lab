#pragma once
#include "esp_err.h"
/* Optional physical SSD1306 display. The button/pet loop does not depend on it. */
esp_err_t display_start(void);
