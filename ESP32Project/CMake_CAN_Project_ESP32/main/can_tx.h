#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "spi_proto_v1.h"

typedef struct {
    bool valid;
    uint32_t token;
    uint8_t status;      /* 0=bus ACK, 1=error/no ACK, 2=busy, 3=queued, 4=timeout */
    uint32_t age_ms;
} can_tx_status_t;

uint32_t can_tx_send(uint8_t channel, bool extended, bool remote, uint32_t can_id,
                     uint8_t dlc, const uint8_t data[8], esp_err_t *error);
void can_tx_on_status(const spi_proto_v1_record_t *record);
bool can_tx_get_status(uint32_t token, can_tx_status_t *status);
