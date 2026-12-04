#pragma once

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

void health_monitor_log_startup(void);
esp_err_t health_monitor_start(TaskHandle_t led_task, TaskHandle_t spi_task);
