#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "spi_proto_v1.h"

typedef struct {
    bool valid;
    uint8_t status;      /* 0=ok, 1=error, 3=queued */
    uint32_t bitrate;
    uint32_t age_ms;
} can_config_status_t;

uint32_t can_config_set(uint8_t channel, uint32_t bitrate, esp_err_t *error);
void can_config_on_status(const spi_proto_v1_record_t *record);
void can_config_invalidate(void);
bool can_config_get(uint8_t channel, can_config_status_t *status);
