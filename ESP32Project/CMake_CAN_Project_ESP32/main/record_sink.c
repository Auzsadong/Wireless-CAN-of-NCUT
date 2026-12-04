#include "record_sink.h"

#include <string.h>

#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/portmacro.h"

#include "spi_link.h"
#include "can_config.h"
#include "can_tx.h"
#include "sd_logger.h"
#include "web_stream.h"

#define SINK_BATCH_MAX 64U

_Static_assert(sizeof(spi_proto_v1_record_t) == 24U,
               "web stream expects the 24-byte CanRecordV1 layout");

static const char *TAG = "sink";
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static record_sink_stats_t s_stats;
static spi_proto_v1_record_t s_batch[SINK_BATCH_MAX];

/* The bench CAN source tags each frame with this fixed ID and 0xA5 marker so
 * the sink can prove sequence continuity end to end. Normal CAN traffic never
 * matches these IDs, so the counters stay zero outside bench tests. */
#define SINK_TEST_ID_BASE 0x300U
#define SINK_TEST_MARKER 0xA5U

static bool decode_test_frame(const spi_proto_v1_record_t *record,
                              uint16_t *run_id,
                              uint16_t *sequence)
{
    if ((record->channel != 1U && record->channel != 2U) ||
        (record->dlc != 8U) || (record->flags != 0U) ||
        (record->frame_type != 0U)) {
        return false;
    }
    /* data[4] carries the transmitting channel. In bus loopback the frame is
     * generated on CAN1 (0x300) and received on CAN2, so comparing the ID with
     * the receiving channel would reject valid bench traffic. */
    const uint8_t source_channel = record->data[4];
    if ((source_channel != 1U) && (source_channel != 2U)) {
        return false;
    }
    if (record->data[5] != SINK_TEST_MARKER) {
        return false;
    }
    if (record->can_id !=
        (SINK_TEST_ID_BASE + (uint32_t)(source_channel - 1U))) {
        return false;
    }
    *sequence = (uint16_t)((uint16_t)record->data[0] |
                           ((uint16_t)record->data[1] << 8));
    *run_id = (uint16_t)((uint16_t)record->data[2] |
                         ((uint16_t)record->data[3] << 8));
    return true;
}

static void sink_process_record(const spi_proto_v1_record_t *record)
{
    /* Reverse-path control/status records are not CAN traffic. */
    if ((record->flags & 0x04U) != 0U) {
        can_config_on_status(record);
        return;
    }
    if ((record->flags & 0x02U) != 0U) {
        can_tx_on_status(record);
        return;
    }

    const uint32_t channel = record->channel;
    uint16_t run_id = 0U;
    uint16_t sequence = 0U;
    uint32_t index;
    bool new_run = false;
    const bool is_test = decode_test_frame(record, &run_id, &sequence);

    s_stats.records_total++;
    if (channel == 1U) {
        s_stats.channel_records[0]++;
    } else if (channel == 2U) {
        s_stats.channel_records[1]++;
    }

    /* SD is the primary sink: enqueue first, then let Wi-Fi have a best-effort
     * copy only while the SD queue has headroom. */
    sd_logger_push((const uint8_t *)record);
    if (!sd_logger_backpressure()) {
        web_stream_push((const uint8_t *)record);
    }

    if (channel == 1U || channel == 2U) {
        index = channel - 1U;
        if (is_test) {
            new_run = !s_stats.seq_valid[index] ||
                      ((uint16_t)s_stats.last_run_id[index] != run_id);
        }
        if (new_run) {
            /* The STM32 time base restarts with a new bench run, so the first
             * timestamp of a run must not be compared with the previous run. */
            s_stats.last_timestamp_us[index] = record->timestamp_us;
        } else {
            if (record->timestamp_us < s_stats.last_timestamp_us[index]) {
                s_stats.timestamp_regressions++;
            }
            s_stats.last_timestamp_us[index] = record->timestamp_us;
        }
    }

    if (!is_test) {
        return;
    }

    s_stats.test_frames++;
    index = channel - 1U;
    if (!s_stats.seq_valid[index]) {
        s_stats.seq_valid[index] = true;
        s_stats.last_run_id[index] = run_id;
        s_stats.expected_seq[index] = (uint32_t)sequence + 1U;
        s_stats.last_seq[index] = sequence;
    } else if ((uint16_t)s_stats.last_run_id[index] != run_id) {
        /* A new STM32 run restarts the per-channel sequence at zero. */
        s_stats.test_restarts++;
        s_stats.last_run_id[index] = run_id;
        s_stats.expected_seq[index] = (uint32_t)sequence + 1U;
        s_stats.last_seq[index] = sequence;
    } else {
        const uint16_t expected = (uint16_t)s_stats.expected_seq[index];
        const uint16_t delta = (uint16_t)(sequence - expected);
        if (delta == 0U) {
            s_stats.expected_seq[index] = (uint32_t)sequence + 1U;
            s_stats.last_seq[index] = sequence;
        } else if (delta < 0x8000U) {
            s_stats.test_gaps++;
            s_stats.test_missing += delta;
            s_stats.expected_seq[index] = (uint32_t)sequence + 1U;
            s_stats.last_seq[index] = sequence;
        } else {
            s_stats.test_duplicates++;
        }
    }

    if (record->data[7] != (uint8_t)(0x5AU ^ (uint8_t)sequence)) {
        s_stats.test_pattern_errors++;
    }
}

static void sink_task(void *arg)
{
    (void)arg;
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));

    int64_t last_log_us = esp_timer_get_time();
    uint32_t logged_total = 0U;

    for (;;) {
        uint32_t batch = 0U;

        portENTER_CRITICAL(&s_mux);
        while (batch < SINK_BATCH_MAX && spi_link_receive_record(&s_batch[batch])) {
            batch++;
        }
        portEXIT_CRITICAL(&s_mux);

        for (uint32_t i = 0U; i < batch; ++i) {
            sink_process_record(&s_batch[i]);
        }
        sd_logger_flush_if_due();

        esp_task_wdt_reset();

        const int64_t now_us = esp_timer_get_time();
        /* Less frequent logs during sustained 4096-byte load: USB console
         * backpressure can otherwise stall the consumer for tens of ms. */
        if (now_us - last_log_us >= 30000000) {
            record_sink_stats_t snapshot;
            spi_link_stats_t link;
            portENTER_CRITICAL(&s_mux);
            snapshot = s_stats;
            portEXIT_CRITICAL(&s_mux);
            spi_link_get_stats(&link);

            if (snapshot.records_total != logged_total) {
                ESP_LOGI(TAG,
                         "records=%u ch1=%u ch2=%u test=%u restarts=%u gaps=%u missing=%u dup=%u pattern_err=%u ts_regress=%u last_seq1=%u last_seq2=%u run1=0x%04x run2=0x%04x",
                         (unsigned)snapshot.records_total,
                         (unsigned)snapshot.channel_records[0],
                         (unsigned)snapshot.channel_records[1],
                         (unsigned)snapshot.test_frames,
                         (unsigned)snapshot.test_restarts,
                         (unsigned)snapshot.test_gaps,
                         (unsigned)snapshot.test_missing,
                         (unsigned)snapshot.test_duplicates,
                         (unsigned)snapshot.test_pattern_errors,
                         (unsigned)snapshot.timestamp_regressions,
                         (unsigned)snapshot.last_seq[0],
                         (unsigned)snapshot.last_seq[1],
                         (unsigned)snapshot.last_run_id[0],
                         (unsigned)snapshot.last_run_id[1]);
                ESP_LOGI(TAG,
                         "spi_queue=%u/%u highwater=%u dispatch_drop=%u",
                         (unsigned)link.protocol.queue_count,
                         (unsigned)link.protocol.queue_capacity,
                         (unsigned)link.protocol.queue_highwater,
                         (unsigned)link.protocol.dispatch_drop);
                logged_total = snapshot.records_total;
            }
            last_log_us = now_us;
        }

        /* At 4096-byte transactions the SPI task can enqueue 169 records per
         * ~3 ms. Only sleep when idle; yield immediately after draining a batch
         * so the 1024-record queue does not overflow. */
        if (batch == 0U) {
            vTaskDelay(1);
        } else {
            taskYIELD();
        }
    }
}

esp_err_t record_sink_start(TaskHandle_t *task_handle)
{
    if (task_handle != NULL) {
        *task_handle = NULL;
    }
    memset(&s_stats, 0, sizeof(s_stats));
    const BaseType_t created = xTaskCreate(
        sink_task,
        "record_sink",
        4096,
        NULL,
        4,
        task_handle);
    return created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void record_sink_get_stats(record_sink_stats_t *stats)
{
    if (stats == NULL) {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    *stats = s_stats;
    portEXIT_CRITICAL(&s_mux);
}
