#include "spi_link.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_slave.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/portmacro.h"

#include "board_io.h"
#include "can_config.h"

#define SPI_HOST SPI2_HOST
#define SPI_MOSI_GPIO CONFIG_APP_SPI_MOSI_GPIO
#define SPI_MISO_GPIO CONFIG_APP_SPI_MISO_GPIO
#define SPI_SCLK_GPIO CONFIG_APP_SPI_SCLK_GPIO
#define SPI_CS_GPIO CONFIG_APP_SPI_CS_GPIO
#define SPI_BUFFER_BYTES CONFIG_APP_SPI_TRANSACTION_BYTES
#define SPI_READY_LOW_HOLD_US 1500U
#define SPI_TX_QUEUE_CAPACITY 256U

#if CONFIG_APP_P3_ELECTRICAL_VALIDATED && CONFIG_APP_READY_ASSERT_ENABLE
#define SPI_P3_HW_ARMED true
#else
#define SPI_P3_HW_ARMED false
#endif

_Static_assert((SPI_BUFFER_BYTES % 4) == 0, "SPI DMA transaction size must be 4-byte aligned");
_Static_assert(SPI_BUFFER_BYTES == SPI_SESSION_V1_L0_TRANSACTION_BYTES,
               "P3-L0 SPI transactions are fixed at 256 bytes");

static const char *TAG = "spi_link";
static uint8_t *s_tx_buffer;
static uint8_t *s_rx_buffer;
static portMUX_TYPE s_stats_mux = portMUX_INITIALIZER_UNLOCKED;
static spi_link_stats_t s_stats;
static spi_session_v1_t s_session;
static spi_proto_v1_record_t s_tx_queue[SPI_TX_QUEUE_CAPACITY];
static uint16_t s_tx_queue_head;
static uint16_t s_tx_queue_tail;
static uint16_t s_tx_queue_count;
static int64_t s_last_control_us;
/* 169 records x 24 B = 4056 B; keep it out of the SPI task stack. */
static spi_proto_v1_record_t s_duplex_records[SPI_SESSION_V1_L0_MAX_RECORDS];
#if CONFIG_APP_SPI_DUPLEX_DIAGNOSTIC
static uint32_t s_diagnostic_record_serial;
static uint32_t s_diagnostic_tx_serial;
#endif
static volatile int64_t s_ready_low_since_us;

static bool enqueue_tx_record_locked(const spi_proto_v1_record_t *record)
{
    if (s_tx_queue_count == SPI_TX_QUEUE_CAPACITY) {
        s_stats.tx_queue_full++;
        return false;
    }
    s_tx_queue[s_tx_queue_head] = *record;
    s_tx_queue_head = (uint16_t)((s_tx_queue_head + 1U) % SPI_TX_QUEUE_CAPACITY);
    s_tx_queue_count++;
    s_stats.tx_records_enqueued++;
    s_stats.tx_queue_count = s_tx_queue_count;
    if (s_tx_queue_count > s_stats.tx_queue_highwater) {
        s_stats.tx_queue_highwater = s_tx_queue_count;
    }
    return true;
}

esp_err_t spi_link_send_record(const spi_proto_v1_record_t *record)
{
    if (record == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t encoded[SPI_PROTO_V1_RECORD_BYTES];
    if (spi_proto_v1_encode_record(encoded, record) != SPI_PROTO_V1_OK) {
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&s_stats_mux);
    if (!s_stats.initialized || !s_stats.hardware_armed) {
        portEXIT_CRITICAL(&s_stats_mux);
        return ESP_ERR_INVALID_STATE;
    }
    const bool queued = enqueue_tx_record_locked(record);
    portEXIT_CRITICAL(&s_stats_mux);
    return queued ? ESP_OK : ESP_ERR_NO_MEM;
}

#if CONFIG_APP_SPI_DUPLEX_DIAGNOSTIC
/* P3 test source on STM32 sends these nine shapes in serial order. */
static bool diagnostic_record_matches(const spi_proto_v1_record_t *record, uint32_t serial)
{
    static const uint32_t ids[9] = {
        0x123U, 0x321U, 0x18DAF110U, 0x18DAF111U, 0x456U,
        0x457U, 0x18DAF120U, 0x18DAF121U, 0x55AU,
    };
    const uint32_t shape = serial % 9U;
    const uint8_t channel = shape < 4U ? 1U : 2U;
    const uint8_t frame_type = (shape == 2U || shape == 3U ||
                                shape == 6U || shape == 7U) ? 1U : 0U;
    const uint8_t dlc = (shape == 1U || shape == 3U || shape == 5U ||
                         shape == 7U || shape == 8U) ? 8U : 0U;
    if (record->channel != channel || record->frame_type != frame_type ||
        record->can_id != ids[shape] || record->flags != 0U ||
        record->dlc != dlc) {
        return false;
    }
    for (uint8_t i = 0U; i < 8U; ++i) {
        const uint8_t expected = dlc == 0U ? 0U :
            (uint8_t)((serial * 13U) ^ ((uint32_t)i * 31U + 0x5AU));
        if (record->data[i] != expected) {
            return false;
        }
    }
    return true;
}

static void make_duplex_test_record(spi_proto_v1_record_t *record, uint32_t serial)
{
    memset(record, 0, sizeof(*record));
    record->channel = (serial & 1U) != 0U ? 2U : 1U;
    record->frame_type = (serial & 2U) != 0U ? 1U : 0U;
    record->dlc = 8U;
    record->can_id = record->frame_type != 0U ?
        (0x18DA0000U | (serial & 0xFFFFU)) :
        (0x500U + (serial % 0x300U));
    record->timestamp_us = serial;
    for (uint8_t i = 0U; i < 8U; ++i) {
        record->data[i] = (uint8_t)((serial * 29U) ^
                                    ((uint32_t)i * 17U + 0xA5U));
    }
}
#endif

static void IRAM_ATTR spi_post_setup_callback(spi_slave_transaction_t *transaction)
{
    (void)transaction;
    if (SPI_P3_HW_ARMED) {
        portENTER_CRITICAL_ISR(&s_stats_mux);
        const int64_t now_us = esp_timer_get_time();
        const int64_t low_since_us = s_ready_low_since_us;
        if (low_since_us > 0) {
            const uint32_t low_width_us = (uint32_t)(now_us - low_since_us);
            if (s_stats.ready_low_min_us == 0U ||
                low_width_us < s_stats.ready_low_min_us) {
                s_stats.ready_low_min_us = low_width_us;
            }
            if (low_width_us > s_stats.ready_low_max_us) {
                s_stats.ready_low_max_us = low_width_us;
            }
            if (low_width_us < SPI_READY_LOW_HOLD_US) {
                s_stats.ready_low_violations++;
            }
        }
        s_stats.ready_assertions++;
        portEXIT_CRITICAL_ISR(&s_stats_mux);
        gpio_set_level((gpio_num_t)CONFIG_APP_READY_GPIO, CONFIG_APP_READY_ACTIVE_LEVEL);
    }
}

static void IRAM_ATTR spi_post_transaction_callback(spi_slave_transaction_t *transaction)
{
    (void)transaction;
    if (SPI_P3_HW_ARMED) {
        /* READY low and the 64-bit timestamp must be one atomic snapshot for
         * the setup ISR; otherwise a torn read fabricates sub-1.5 ms widths. */
        portENTER_CRITICAL_ISR(&s_stats_mux);
        gpio_set_level((gpio_num_t)CONFIG_APP_READY_GPIO, !CONFIG_APP_READY_ACTIVE_LEVEL);
        s_ready_low_since_us = esp_timer_get_time();
        portEXIT_CRITICAL_ISR(&s_stats_mux);
    }
}

static void record_transaction_error(void)
{
    portENTER_CRITICAL(&s_stats_mux);
    s_stats.transaction_errors++;
    portEXIT_CRITICAL(&s_stats_mux);
}

static void record_completed_transaction(uint32_t bits)
{
    const uint64_t now_us = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL(&s_stats_mux);
    if (s_stats.completed_transactions == 0U) {
        s_stats.first_completion_us = now_us;
    }
    s_stats.last_completion_us = now_us;
    s_stats.completed_transactions++;
    s_stats.last_transaction_bits = bits;
    if (bits != (SPI_BUFFER_BYTES * 8U)) {
        s_stats.short_transactions++;
    }
    if (gpio_get_level((gpio_num_t)CONFIG_APP_NOTIFY_GPIO) != 0) {
        s_stats.notify_high_samples++;
    }
    portEXIT_CRITICAL(&s_stats_mux);
}

void spi_link_get_stats(spi_link_stats_t *stats)
{
    if (stats == NULL) {
        return;
    }
    portENTER_CRITICAL(&s_stats_mux);
    *stats = s_stats;
    spi_session_v1_snapshot(&s_session, &stats->protocol);
    portEXIT_CRITICAL(&s_stats_mux);
}

bool spi_link_receive_record(spi_proto_v1_record_t *record)
{
    if (record == NULL) {
        return false;
    }
    portENTER_CRITICAL(&s_stats_mux);
    const bool available = spi_session_v1_pop_record(&s_session, record);
    portEXIT_CRITICAL(&s_stats_mux);
    return available;
}

bool spi_link_request_time_set(uint64_t utc_epoch)
{
    if (utc_epoch < 1700000000ULL) {
        return false;
    }
    portENTER_CRITICAL(&s_stats_mux);
    spi_session_v1_request_time_set(&s_session, utc_epoch);
    portEXIT_CRITICAL(&s_stats_mux);
    return true;
}

bool spi_link_get_rtc_time(uint64_t *utc_epoch, bool *valid, uint8_t *status_code)
{
    portENTER_CRITICAL(&s_stats_mux);
    const bool result = spi_session_v1_get_time_status(
        &s_session, utc_epoch, valid, status_code);
    portEXIT_CRITICAL(&s_stats_mux);
    return result;
}

static void spi_receiver_task(void *arg)
{
    (void)arg;
    spi_slave_transaction_t transaction = {0};
    spi_proto_v1_header_t outgoing_header = {0};

    for (;;) {
        uint16_t duplex_count = 0U;
        portENTER_CRITICAL(&s_stats_mux);
#if CONFIG_APP_SPI_DUPLEX_DIAGNOSTIC
        if (s_tx_queue_count == 0U && s_session.hello_sent &&
            s_session.next_tx_seq <
                (CONFIG_APP_SPI_DUPLEX_TARGET_TRANSACTIONS - 1U)) {
            for (uint16_t i = 0U; i < SPI_SESSION_V1_L0_MAX_RECORDS; ++i) {
                spi_proto_v1_record_t generated;
                make_duplex_test_record(&generated, s_diagnostic_tx_serial++);
                (void)enqueue_tx_record_locked(&generated);
            }
        }
#endif
        if (s_session.hello_sent) {
            const int64_t now_us = esp_timer_get_time();
            const bool time_pending = s_session.time_request_pending;
            const int64_t interval_us = time_pending ? 200000 : 1000000;
            if (now_us - s_last_control_us >= interval_us) {
                /* Insert an empty PING (with the 16 B time payload) without
                 * consuming queued CAN records. */
                s_last_control_us = now_us;
                duplex_count = 0U;
            } else {
                duplex_count = s_tx_queue_count < SPI_SESSION_V1_L0_MAX_RECORDS ?
                    s_tx_queue_count : SPI_SESSION_V1_L0_MAX_RECORDS;
                for (uint16_t i = 0U; i < duplex_count; ++i) {
                    s_duplex_records[i] = s_tx_queue[
                        (s_tx_queue_tail + i) % SPI_TX_QUEUE_CAPACITY];
                }
            }
        }
        const spi_proto_v1_result_t encode_result = spi_session_v1_prepare_tx_records(
            &s_session,
            s_tx_buffer,
            SPI_BUFFER_BYTES,
            duplex_count != 0U ? s_duplex_records : NULL,
            duplex_count,
            &outgoing_header);
        portEXIT_CRITICAL(&s_stats_mux);
        if (encode_result != SPI_PROTO_V1_OK) {
            ESP_LOGE(TAG, "failed to prepare SPI V1 packet: %d", (int)encode_result);
            record_transaction_error();
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        memset(s_rx_buffer, 0, SPI_BUFFER_BYTES);
        transaction.length = SPI_BUFFER_BYTES * 8U;
        transaction.tx_buffer = s_tx_buffer;
        transaction.rx_buffer = s_rx_buffer;

        /* This task is created only after the electrical-validation interlock is enabled. */
        esp_err_t result = spi_slave_queue_trans(SPI_HOST, &transaction, portMAX_DELAY);
        if (result != ESP_OK) {
            record_transaction_error();
            ESP_LOGE(TAG, "SPI transaction queue failed: %s", esp_err_to_name(result));
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        spi_slave_transaction_t *completed = NULL;
        do {
            result = spi_slave_get_trans_result(
                SPI_HOST,
                &completed,
                pdMS_TO_TICKS(1000));
            if (result == ESP_ERR_TIMEOUT) {
                portENTER_CRITICAL(&s_stats_mux);
                s_stats.ready_timeouts++;
                portEXIT_CRITICAL(&s_stats_mux);
            }
        } while (result == ESP_ERR_TIMEOUT);

        if ((result != ESP_OK) || (completed != &transaction)) {
            if (result == ESP_ERR_TIMEOUT) {
                portENTER_CRITICAL(&s_stats_mux);
                s_stats.ready_timeouts++;
                portEXIT_CRITICAL(&s_stats_mux);
            }
            record_transaction_error();
            ESP_LOGE(TAG, "SPI transaction failed: %s", esp_err_to_name(result));
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        const uint32_t received_bits = (uint32_t)transaction.trans_len;
        record_completed_transaction(received_bits);
        if (received_bits == (SPI_BUFFER_BYTES * 8U)) {
            portENTER_CRITICAL(&s_stats_mux);
            spi_session_v1_complete_tx(&s_session, &outgoing_header, true);
            for (uint16_t i = 0U; i < duplex_count; ++i) {
                s_tx_queue_tail = (uint16_t)((s_tx_queue_tail + 1U) %
                                              SPI_TX_QUEUE_CAPACITY);
            }
            s_tx_queue_count -= duplex_count;
            s_stats.tx_queue_count = s_tx_queue_count;
            s_stats.tx_records_sent += duplex_count;
#if CONFIG_APP_SPI_DUPLEX_DIAGNOSTIC
            s_stats.diagnostic_tx_records += duplex_count;
#endif
            const bool prior_remote_valid = s_session.remote_session_valid;
            const uint32_t prior_remote_session = s_session.remote_session_id;
            const bool accepted = spi_session_v1_process_rx(
                &s_session, s_rx_buffer, SPI_BUFFER_BYTES);
            if (accepted &&
                s_session.remote_session_id != prior_remote_session &&
                (prior_remote_valid || s_session.next_tx_seq > 1U)) {
                uint32_t local_session_id = 0U;
                while (local_session_id == 0U) {
                    local_session_id = esp_random();
                }
                can_config_invalidate();
                spi_session_v1_restart_local(&s_session, local_session_id);
#if CONFIG_APP_SPI_DUPLEX_DIAGNOSTIC
                s_diagnostic_record_serial = 0U;
                s_diagnostic_tx_serial = 0U;
#endif
            }
#if CONFIG_APP_SPI_DUPLEX_DIAGNOSTIC
            /* P3 diagnostic sink: keep the bounded queue clear during the
             * 1000-transaction run and verify every deterministic record. */
            spi_proto_v1_record_t diagnostic_record;
            while (spi_session_v1_pop_record(&s_session, &diagnostic_record)) {
                if (!diagnostic_record_matches(&diagnostic_record,
                                               s_diagnostic_record_serial)) {
                    s_stats.diagnostic_record_mismatch++;
                }
                s_stats.diagnostic_records_checked++;
                s_diagnostic_record_serial++;
            }
#endif
            portEXIT_CRITICAL(&s_stats_mux);
        }
        /* Hold READY low for at least 1.5 ms from its actual assertion.
         * The ISR timestamp and the next setup timestamp bracket the GPIO
         * calls, so the recorded width is a conservative software estimate. */
        portENTER_CRITICAL(&s_stats_mux);
        const int64_t ready_low_since_us = s_ready_low_since_us;
        portEXIT_CRITICAL(&s_stats_mux);
        const int64_t ready_low_deadline_us =
            ready_low_since_us + SPI_READY_LOW_HOLD_US;
        const int64_t now_us = esp_timer_get_time();
        if (now_us < ready_low_deadline_us) {
            esp_rom_delay_us((uint32_t)(ready_low_deadline_us - now_us));
        }
    }
}

esp_err_t spi_link_start(TaskHandle_t *task_handle)
{
    if (task_handle != NULL) {
        *task_handle = NULL;
    }
    if ((SPI_BUFFER_BYTES % 4) != 0) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(&s_stats, 0, sizeof(s_stats));
    uint32_t local_session_id = 0U;
    while (local_session_id == 0U) {
        local_session_id = esp_random();
    }
    spi_session_v1_init(&s_session, local_session_id);
    s_stats.initialized = true;
    s_stats.hardware_armed = SPI_P3_HW_ARMED;

    if (!SPI_P3_HW_ARMED) {
        ESP_LOGW(TAG,
                 "P3 hardware interlock CLOSED: no SPI2 initialization, no SPI task, READY GPIO%d remains high-impedance",
                 CONFIG_APP_READY_GPIO);
        ESP_LOGI(TAG,
                 "SPI V1 codec/session initialized: mode=0 transaction=%u bytes queue=%u records local_session=0x%08" PRIx32,
                 SPI_BUFFER_BYTES,
                 SPI_SESSION_V1_QUEUE_CAPACITY,
                 s_session.local_session_id);
        return ESP_OK;
    }

    const spi_bus_config_t bus_config = {
        .mosi_io_num = SPI_MOSI_GPIO,
        .miso_io_num = SPI_MISO_GPIO,
        .sclk_io_num = SPI_SCLK_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = SPI_BUFFER_BYTES,
    };
    const spi_slave_interface_config_t slave_config = {
        .spics_io_num = SPI_CS_GPIO,
        .flags = 0,
        .queue_size = 1,
        .mode = 0,
        .post_setup_cb = spi_post_setup_callback,
        .post_trans_cb = spi_post_transaction_callback,
    };

    esp_err_t result = spi_slave_initialize(
        SPI_HOST,
        &bus_config,
        &slave_config,
        SPI_DMA_CH_AUTO);
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "spi_slave_initialize failed: %s", esp_err_to_name(result));
        portENTER_CRITICAL(&s_stats_mux);
        s_stats.initialized = false;
        s_stats.hardware_armed = false;
        portEXIT_CRITICAL(&s_stats_mux);
        return result;
    }

    s_tx_buffer = spi_bus_dma_memory_alloc(
        SPI_HOST,
        SPI_BUFFER_BYTES,
        MALLOC_CAP_INTERNAL);
    s_rx_buffer = spi_bus_dma_memory_alloc(
        SPI_HOST,
        SPI_BUFFER_BYTES,
        MALLOC_CAP_INTERNAL);
    if ((s_tx_buffer == NULL) || (s_rx_buffer == NULL)) {
        ESP_LOGE(TAG, "failed to allocate %u-byte SPI DMA buffers", SPI_BUFFER_BYTES);
        free(s_tx_buffer);
        free(s_rx_buffer);
        s_tx_buffer = NULL;
        s_rx_buffer = NULL;
        (void)spi_slave_free(SPI_HOST);
        portENTER_CRITICAL(&s_stats_mux);
        s_stats.initialized = false;
        s_stats.hardware_armed = false;
        portEXIT_CRITICAL(&s_stats_mux);
        return ESP_ERR_NO_MEM;
    }

    memset(s_tx_buffer, 0, SPI_BUFFER_BYTES);
    memset(s_rx_buffer, 0, SPI_BUFFER_BYTES);

    ESP_LOGI(TAG,
             "SPI2 Slave V1: CS=%d MOSI=%d MISO=%d SCLK=%d mode=0 DMA=%u bytes READY GPIO%d active=%d",
             SPI_CS_GPIO,
             SPI_MOSI_GPIO,
             SPI_MISO_GPIO,
             SPI_SCLK_GPIO,
             SPI_BUFFER_BYTES,
             CONFIG_APP_READY_GPIO,
             CONFIG_APP_READY_ACTIVE_LEVEL);

    const BaseType_t task_result = xTaskCreate(
        spi_receiver_task,
        "spi_receiver",
        6144,
        NULL,
        5,
        task_handle);
    if (task_result != pdPASS) {
        portENTER_CRITICAL(&s_stats_mux);
        s_stats.initialized = false;
        s_stats.hardware_armed = false;
        portEXIT_CRITICAL(&s_stats_mux);
        (void)spi_slave_free(SPI_HOST);
        free(s_tx_buffer);
        free(s_rx_buffer);
        s_tx_buffer = NULL;
        s_rx_buffer = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
