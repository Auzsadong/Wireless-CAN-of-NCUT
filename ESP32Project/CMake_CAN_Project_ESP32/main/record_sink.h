#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

typedef struct {
    uint32_t records_total;
    uint32_t channel_records[2];
    uint32_t test_frames;
    uint32_t test_restarts;
    uint32_t test_gaps;
    uint32_t test_missing;
    uint32_t test_duplicates;
    uint32_t test_pattern_errors;
    uint32_t timestamp_regressions;
    uint32_t queue_highwater;
    uint32_t last_seq[2];
    uint32_t expected_seq[2];
    uint32_t last_run_id[2];
    bool seq_valid[2];
    uint64_t last_timestamp_us[2];
} record_sink_stats_t;

esp_err_t record_sink_start(TaskHandle_t *task_handle);
void record_sink_get_stats(record_sink_stats_t *stats);
