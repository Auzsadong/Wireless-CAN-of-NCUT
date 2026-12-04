#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool rtc_valid;
    uint8_t rtc_status;
    uint64_t rtc_epoch;
    bool browser_valid;
    uint64_t browser_epoch;
    int64_t drift_seconds;
    uint32_t last_set_age_s;
    uint32_t set_count;
    uint32_t fail_count;
} time_sync_status_t;

void time_sync_start(void);
void time_sync_on_browser_epoch(uint64_t utc_epoch, bool force);
void time_sync_get_status(time_sync_status_t *status);
