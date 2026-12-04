#include <stdbool.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "board_io.h"
#include "health_monitor.h"
#include "record_sink.h"
#include "sd_led.h"
#include "sd_logger.h"
#include "spi_link.h"
#include "time_sync.h"
#include "web_server.h"
#include "web_stream.h"
#include "wifi_ap.h"
#if PSEUDO_DATA_TEST
#include "pseudo_data.h"
#endif
#if CONFIG_APP_PROTOCOL_SELFTEST
#include "spi_proto_v1_selftest.h"
#endif

static const char *TAG = "p1_app";
static TaskHandle_t s_led_task_handle;

static void status_led_task(void *arg)
{
    (void)arg;
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));

    bool led_on = false;
    for (;;) {
        led_on = !led_on;
        ESP_ERROR_CHECK(board_io_set_status_led(led_on));
        ESP_ERROR_CHECK(esp_task_wdt_reset());
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(board_io_init());
    health_monitor_log_startup();
    (void)sd_led_start();

    esp_err_t nvs_result = nvs_flash_init();
    if (nvs_result == ESP_ERR_NVS_NO_FREE_PAGES || nvs_result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_result = nvs_flash_init();
    }
    if (nvs_result != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(nvs_result));
    }

#if CONFIG_APP_PROTOCOL_SELFTEST
    ESP_ERROR_CHECK(spi_proto_v1_selftest());
#endif

    BaseType_t task_result = xTaskCreate(
        status_led_task,
        "status_led",
        2048,
        NULL,
        3,
        &s_led_task_handle);
    if (task_result != pdPASS) {
        ESP_LOGE(TAG, "failed to create status_led task");
        s_led_task_handle = NULL;
    }

    /* Start the SD writer before SPI/Wi-Fi: it only allocates PSRAM and a
     * task, then mounts in the background while the rest of the system boots.
     * SPI has the higher task priority and is never blocked by SD I/O. */
    if (sd_logger_start() != ESP_OK) {
        ESP_LOGE(TAG, "SD logger unavailable; continuing with SPI/web");
    }

    TaskHandle_t spi_task_handle = NULL;
    const esp_err_t spi_result = spi_link_start(&spi_task_handle);
    if (spi_result != ESP_OK) {
        ESP_LOGE(TAG, "SPI2 Slave init failed: %s", esp_err_to_name(spi_result));
    }
    time_sync_start();

    if (nvs_result == ESP_OK) {
        if (wifi_ap_start() == ESP_OK) {
            httpd_handle_t web_server = NULL;
            if (web_server_start(&web_server) == ESP_OK) {
                if (web_stream_start(web_server) != ESP_OK) {
                    ESP_LOGE(TAG, "web stream unavailable");
                }
            }
        } else {
            ESP_LOGE(TAG, "Wi-Fi AP start failed; web monitor disabled");
        }
    }

    TaskHandle_t sink_task_handle = NULL;
    const esp_err_t sink_result = record_sink_start(&sink_task_handle);
    if (sink_result != ESP_OK) {
        ESP_LOGE(TAG, "record sink task unavailable: %s", esp_err_to_name(sink_result));
    }
    (void)sink_task_handle;

#if PSEUDO_DATA_TEST
    TaskHandle_t pseudo_task_handle = NULL;
    const esp_err_t pseudo_result = pseudo_data_start(&pseudo_task_handle);
    if (pseudo_result != ESP_OK) {
        ESP_LOGE(TAG, "pseudo data task unavailable: %s", esp_err_to_name(pseudo_result));
    }
    (void)pseudo_task_handle;
#endif

    const esp_err_t health_result = health_monitor_start(
        s_led_task_handle,
        spi_task_handle);
    if (health_result != ESP_OK) {
        ESP_LOGE(TAG,
                 "health monitor task unavailable: %s",
                 esp_err_to_name(health_result));
    }
}
