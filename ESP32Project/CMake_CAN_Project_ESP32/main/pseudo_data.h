#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* Test-only synthetic ZC/NW record source. Never compiled into production
 * unless PSEUDO_DATA_TEST is explicitly enabled. */
esp_err_t pseudo_data_start(TaskHandle_t *task_handle);
