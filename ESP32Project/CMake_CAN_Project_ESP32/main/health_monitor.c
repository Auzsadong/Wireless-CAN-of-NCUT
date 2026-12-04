#include "health_monitor.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_err.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "board_io.h"
#include "spi_link.h"

static const char *TAG = "health";
static TaskHandle_t s_led_task;
static TaskHandle_t s_spi_task;
static uint32_t s_flash_size_bytes;

static const char *reset_reason_name(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_UNKNOWN: return "unknown";
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_EXT: return "external-reset";
    case ESP_RST_SW: return "software-reset";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "interrupt-watchdog";
    case ESP_RST_TASK_WDT: return "task-watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_DEEPSLEEP: return "deep-sleep-wakeup";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO: return "sdio";
    case ESP_RST_USB: return "usb-peripheral";
    case ESP_RST_JTAG: return "jtag";
    case ESP_RST_EFUSE: return "efuse";
    case ESP_RST_PWR_GLITCH: return "power-glitch";
    case ESP_RST_CPU_LOCKUP: return "cpu-lockup";
    default: return "other";
    }
}

static uint32_t task_stack_low_water_bytes(TaskHandle_t task)
{
    return task == NULL ? 0 : (uint32_t)uxTaskGetStackHighWaterMark(task);
}

void health_monitor_log_startup(void)
{
    const esp_reset_reason_t reset_reason = esp_reset_reason();
    esp_chip_info_t chip_info = {0};
    const esp_app_desc_t *app_desc = esp_app_get_description();

    esp_chip_info(&chip_info);
    if (esp_flash_get_size(esp_flash_default_chip, &s_flash_size_bytes) != ESP_OK) {
        s_flash_size_bytes = 0;
    }

    ESP_LOGI(TAG,
             "P3 boot: firmware=%s idf=%s target=%s build=%s %s",
             app_desc->version,
             esp_get_idf_version(),
             CONFIG_IDF_TARGET,
             __DATE__,
             __TIME__);
    ESP_LOGI(TAG,
             "reset_reason=%s (%d) chip=ESP32-S3 revision=%d cores=%d features=0x%" PRIx32,
             reset_reason_name(reset_reason),
             (int)reset_reason,
             chip_info.revision,
             chip_info.cores,
             chip_info.features);
    ESP_LOGI(TAG,
             "flash_bytes=%" PRIu32 " psram_initialized=%s psram_bytes=%u psram_free_bytes=%u",
             s_flash_size_bytes,
             esp_psram_is_initialized() ? "yes" : "no",
             (unsigned)(esp_psram_is_initialized() ? esp_psram_get_size() : 0),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
}

static void log_health_snapshot(void)
{
    spi_link_stats_t spi_stats = {0};
    spi_link_get_stats(&spi_stats);

    const bool psram_initialized = esp_psram_is_initialized();
    const uint32_t internal_free = (uint32_t)heap_caps_get_free_size(
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const uint32_t internal_min = (uint32_t)heap_caps_get_minimum_free_size(
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const uint32_t psram_free = (uint32_t)heap_caps_get_free_size(
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    const uint32_t psram_min = (uint32_t)heap_caps_get_minimum_free_size(
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    const int card_detect_level = board_io_get_card_detect_level();
    const esp_app_desc_t *app_desc = esp_app_get_description();

    ESP_LOGI(TAG,
             "health fw=%s idf=%s uptime_ms=%" PRId64 " reset_reason=%s flash_bytes=%" PRIu32,
             app_desc->version,
             esp_get_idf_version(),
             esp_timer_get_time() / 1000,
             reset_reason_name(esp_reset_reason()),
             s_flash_size_bytes);
    ESP_LOGI(TAG,
             "memory internal_free=%" PRIu32 " internal_min=%" PRIu32 " psram_init=%s psram_free=%" PRIu32 " psram_min=%" PRIu32,
             internal_free,
             internal_min,
             psram_initialized ? "yes" : "no",
             psram_free,
             psram_min);
    ESP_LOGI(TAG,
             "tasks stack_min_bytes{health=%" PRIu32 ",led=%" PRIu32 ",spi=%" PRIu32 "} watchdog=enabled(timeout=%ds,panic=no)",
             task_stack_low_water_bytes(xTaskGetCurrentTaskHandle()),
             task_stack_low_water_bytes(s_led_task),
             task_stack_low_water_bytes(s_spi_task),
             CONFIG_ESP_TASK_WDT_TIMEOUT_S);
    ESP_LOGI(TAG,
             "io ready_level=%d ready_assert=%s notify_level=%d card_detect_level=%d card=%s sd_power=%s",
             board_io_get_spi_ready_level(),
             board_io_ready_assert_enabled() ? "enabled-polarity-unverified" : "disabled-high-impedance",
             board_io_get_stm_notify_level(),
             card_detect_level,
             board_io_get_card_state_name(card_detect_level),
             board_io_get_sd_power_mode_name());
    ESP_LOGI(TAG,
             "spi2 state=%s hw_armed=%s transactions=%" PRIu32 " errors=%" PRIu32 " short=%" PRIu32 " last_bits=%" PRIu32,
             spi_stats.initialized ? "protocol-ready" : "failed-or-not-started",
             spi_stats.hardware_armed ? "yes" : "no-interlock-closed",
             spi_stats.completed_transactions,
             spi_stats.transaction_errors,
             spi_stats.short_transactions,
             spi_stats.last_transaction_bits);
    ESP_LOGI(TAG,
             "spi_v1 rx=%" PRIu32 " tx=%" PRIu32 " crc_fail=%" PRIu32 " protocol_fail=%" PRIu32 " seq_gap=%" PRIu32 "/missing:%" PRIu32 " duplicate=%" PRIu32,
             spi_stats.protocol.spi_rx_packets,
             spi_stats.protocol.spi_tx_packets,
             spi_stats.protocol.spi_crc_fail,
             spi_stats.protocol.spi_protocol_fail,
             spi_stats.protocol.spi_seq_gap_events,
             spi_stats.protocol.spi_seq_missing,
             spi_stats.protocol.spi_duplicate);
    ESP_LOGI(TAG,
             "spi_v1 session local=0x%08" PRIx32 " remote=0x%08" PRIx32 " recovery=%" PRIu32 " ack=%" PRIu32 " ack_invalid=%" PRIu32 " ready_assert=%" PRIu32 " ready_timeout=%" PRIu32,
             spi_stats.protocol.spi_tx_session_id,
             spi_stats.protocol.spi_rx_session_id,
             spi_stats.protocol.spi_session_recovery_count,
             spi_stats.protocol.spi_ack_received,
             spi_stats.protocol.spi_ack_invalid,
             spi_stats.ready_assertions,
             spi_stats.ready_timeouts);
    ESP_LOGI(TAG,
             "spi_v1 records queued=%" PRIu32 " popped=%" PRIu32 " queue=%u/%u highwater=%" PRIu32 " dispatch_drop=%" PRIu32 " notify_high_samples=%" PRIu32,
             spi_stats.protocol.spi_records_queued,
             spi_stats.protocol.spi_records_popped,
             spi_stats.protocol.queue_count,
             spi_stats.protocol.queue_capacity,
             spi_stats.protocol.queue_highwater,
             spi_stats.protocol.dispatch_drop,
             spi_stats.notify_high_samples);
    const uint64_t elapsed_us = spi_stats.last_completion_us > spi_stats.first_completion_us
                                    ? spi_stats.last_completion_us - spi_stats.first_completion_us
                                    : 0U;
    const uint64_t wire_bytes = (uint64_t)spi_stats.completed_transactions *
                                CONFIG_APP_SPI_TRANSACTION_BYTES;
    const uint64_t useful_bytes = (uint64_t)spi_stats.protocol.spi_records_queued * 24U;
    ESP_LOGI(TAG,
             "spi_v1 diagnostic checked=%" PRIu32 " mismatch=%" PRIu32
             " elapsed_us=%" PRIu64 " wire_bytes=%" PRIu64 " record_bytes=%" PRIu64,
             spi_stats.diagnostic_records_checked,
             spi_stats.diagnostic_record_mismatch,
             elapsed_us,
             wire_bytes,
             useful_bytes);
    ESP_LOGI(TAG,
             "spi_ready low_min_us=%" PRIu32 " low_max_us=%" PRIu32
             " low_violations=%" PRIu32,
             spi_stats.ready_low_min_us,
             spi_stats.ready_low_max_us,
             spi_stats.ready_low_violations);
    ESP_LOGI(TAG, "spi_duplex tx_records=%" PRIu32,
             spi_stats.diagnostic_tx_records);
    ESP_LOGI(TAG,
             "spi_tx_queue enqueued=%" PRIu32 " sent=%" PRIu32
             " pending=%u highwater=%" PRIu32 " full=%" PRIu32,
             spi_stats.tx_records_enqueued,
             spi_stats.tx_records_sent,
             spi_stats.tx_queue_count,
             spi_stats.tx_queue_highwater,
             spi_stats.tx_queue_full);
}

static void health_monitor_task(void *arg)
{
    (void)arg;
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));

    for (;;) {
        ESP_ERROR_CHECK(esp_task_wdt_reset());
        log_health_snapshot();
        ESP_ERROR_CHECK(esp_task_wdt_reset());
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

esp_err_t health_monitor_start(TaskHandle_t led_task, TaskHandle_t spi_task)
{
    s_led_task = led_task;
    s_spi_task = spi_task;
    const BaseType_t result = xTaskCreate(
        health_monitor_task,
        "health_monitor",
        4096,
        NULL,
        3,
        NULL);
    return result == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
