#pragma once

#include "esp_err.h"

/* GPIO1 SD status LED: 2 Hz idle, 4 Hz read, 10 Hz write, steady on fault. */
esp_err_t sd_led_start(void);
