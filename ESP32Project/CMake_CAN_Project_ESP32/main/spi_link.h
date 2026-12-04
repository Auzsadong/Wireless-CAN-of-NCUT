#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "spi_proto_v1.h"
#include "spi_session_v1.h"

typedef struct {
    bool initialized;
    bool hardware_armed;
    uint32_t completed_transactions;
    uint32_t transaction_errors;
    uint32_t short_transactions;
    uint32_t ready_assertions;
    uint32_t ready_timeouts;
    uint32_t ready_low_min_us;
    uint32_t ready_low_max_us;
    uint32_t ready_low_violations;
    uint32_t notify_high_samples;
    uint32_t last_transaction_bits;
    uint32_t diagnostic_records_checked;
    uint32_t diagnostic_record_mismatch;
    uint32_t diagnostic_tx_records;
    uint32_t tx_records_enqueued;
    uint32_t tx_records_sent;
    uint32_t tx_queue_full;
    uint32_t tx_queue_highwater;
    uint16_t tx_queue_count;
    uint64_t first_completion_us;
    uint64_t last_completion_us;
    spi_session_v1_stats_t protocol;
} spi_link_stats_t;

esp_err_t spi_link_start(TaskHandle_t *task_handle);
void spi_link_get_stats(spi_link_stats_t *stats);
bool spi_link_receive_record(spi_proto_v1_record_t *record);
esp_err_t spi_link_send_record(const spi_proto_v1_record_t *record);
bool spi_link_request_time_set(uint64_t utc_epoch);
bool spi_link_get_rtc_time(uint64_t *utc_epoch, bool *valid, uint8_t *status_code);
