#include "time_sync.h"

#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/portmacro.h"

#include "sd_logger.h"
#include "spi_link.h"

#define TIME_SYNC_WRITE_DRIFT_S 2
#define TIME_SYNC_MIN_INTERVAL_US (60LL * 1000LL * 1000LL)
#define TIME_SYNC_BROWSER_AUTHORITY_US (300LL * 1000LL * 1000LL)

static const char *TAG = "time_sync";

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_browser_valid;
static uint64_t s_browser_epoch;
static int64_t s_browser_us;
static int64_t s_last_request_us;
static uint32_t s_set_count;
static uint32_t s_fail_count;

static bool time_is_valid(uint64_t epoch)
{
    return epoch > 1700000000ULL && epoch < 4102444800ULL;
}

static void apply_esp_time(uint64_t epoch)
{
    const time_t now = time(NULL);
    const int64_t diff = (int64_t)epoch - (int64_t)now;
    if (diff > 1 || diff < -1) {
        sd_logger_set_time((time_t)epoch);
    }
}

void time_sync_on_browser_epoch(uint64_t utc_epoch, bool force)
{
    if (!time_is_valid(utc_epoch)) {
        return;
    }

    const int64_t now_us = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    s_browser_valid = true;
    s_browser_epoch = utc_epoch;
    s_browser_us = now_us;
    portEXIT_CRITICAL(&s_mux);

    /* Browser time is the user-visible authority; set ESP32 immediately. */
    apply_esp_time(utc_epoch);

    uint64_t rtc_epoch = 0U;
    bool rtc_valid = false;
    uint8_t rtc_status = 0U;
    (void)spi_link_get_rtc_time(&rtc_epoch, &rtc_valid, &rtc_status);

    const int64_t drift = (int64_t)utc_epoch - (int64_t)rtc_epoch;
    const bool needs_write = force || !rtc_valid || drift > 2 || drift < -2;
    const bool interval_ok = force || s_last_request_us == 0 ||
                             (now_us - s_last_request_us) >= TIME_SYNC_MIN_INTERVAL_US;
    if (needs_write && interval_ok) {
        if (spi_link_request_time_set(utc_epoch)) {
            portENTER_CRITICAL(&s_mux);
            s_last_request_us = now_us;
            s_set_count++;
            portEXIT_CRITICAL(&s_mux);
            ESP_LOGI(TAG, "requested STM32 RTC set: epoch=%llu force=%d drift=%lld",
                     (unsigned long long)utc_epoch, force ? 1 : 0,
                     (long long)drift);
        }
    } else {
        ESP_LOGD(TAG, "RTC write skipped: valid=%d drift=%lld interval=%d",
                 rtc_valid ? 1 : 0, (long long)drift, interval_ok ? 1 : 0);
    }
}

void time_sync_get_status(time_sync_status_t *status)
{
    if (status == NULL) {
        return;
    }
    uint64_t rtc_epoch = 0U;
    bool rtc_valid = false;
    uint8_t rtc_status = 0U;
    (void)spi_link_get_rtc_time(&rtc_epoch, &rtc_valid, &rtc_status);

    const int64_t now_us = esp_timer_get_time();
    const time_t now = time(NULL);
    portENTER_CRITICAL(&s_mux);
    status->browser_valid = s_browser_valid;
    status->browser_epoch = s_browser_epoch;
    status->last_set_age_s = s_last_request_us == 0
                                 ? UINT32_MAX
                                 : (uint32_t)((now_us - s_last_request_us) / 1000000LL);
    status->set_count = s_set_count;
    status->fail_count = s_fail_count;
    portEXIT_CRITICAL(&s_mux);
    status->rtc_valid = rtc_valid;
    status->rtc_status = rtc_status;
    status->rtc_epoch = rtc_epoch;
    status->drift_seconds = rtc_valid ? (int64_t)now - (int64_t)rtc_epoch : 0;
}

static void time_sync_task(void *arg)
{
    (void)arg;
    uint8_t previous_status = 0xFFU;

    for (;;) {
        uint64_t rtc_epoch = 0U;
        bool rtc_valid = false;
        uint8_t rtc_status = 0U;
        (void)spi_link_get_rtc_time(&rtc_epoch, &rtc_valid, &rtc_status);

        if (rtc_status != 0U && rtc_status != previous_status) {
            portENTER_CRITICAL(&s_mux);
            s_fail_count++;
            portEXIT_CRITICAL(&s_mux);
            ESP_LOGW(TAG, "STM32 RTC status=%u", (unsigned)rtc_status);
        }
        previous_status = rtc_status;

        const int64_t now_us = esp_timer_get_time();
        portENTER_CRITICAL(&s_mux);
        const bool browser_authority = s_browser_valid &&
            (now_us - s_browser_us) < TIME_SYNC_BROWSER_AUTHORITY_US;
        portEXIT_CRITICAL(&s_mux);

        if (rtc_valid && !browser_authority) {
            apply_esp_time(rtc_epoch);
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void time_sync_start(void)
{
    const BaseType_t created = xTaskCreatePinnedToCore(
        time_sync_task, "time_sync", 3072, NULL, 2, NULL, 0);
    if (created != pdPASS) {
        ESP_LOGE(TAG, "failed to create time_sync task");
    }
}
