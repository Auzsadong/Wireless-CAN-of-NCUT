#include "sd_led.h"

#include <stdbool.h>

#include "board_io.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "sd_logger.h"

static const char *TAG = "sd_led";

static void sd_led_task(void *arg)
{
    (void)arg;
    bool level = false;
    int64_t last_toggle_us = esp_timer_get_time();

    for (;;) {
        sd_logger_stats_t stats;
        sd_logger_get_stats(&stats);

        int64_t half_period_us = 0;
        bool steady_on = false;
        if (stats.fault) {
            steady_on = true;
        } else if (!stats.mounted) {
            half_period_us = 0;
        } else if (stats.write_active) {
            half_period_us = 50000;   /* 10 Hz */
        } else if (stats.read_active) {
            half_period_us = 125000;  /* 4 Hz */
        } else {
            half_period_us = 250000;  /* 2 Hz */
        }

        const int64_t now = esp_timer_get_time();
        if (steady_on) {
            level = true;
            last_toggle_us = now;
        } else if (half_period_us == 0) {
            level = false;
            last_toggle_us = now;
        } else if (now - last_toggle_us >= half_period_us) {
            level = !level;
            last_toggle_us = now;
        }
        (void)board_io_set_sd_led(level);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

esp_err_t sd_led_start(void)
{
    const BaseType_t created = xTaskCreatePinnedToCore(
        sd_led_task, "sd_led", 2048, NULL, 2, NULL, 1);
    if (created != pdPASS) {
        ESP_LOGE(TAG, "failed to create sd_led task");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
