#include "can_tx.h"

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

#include "spi_link.h"

static const char *TAG = "can_tx";

#define CAN_TX_HISTORY 32U

typedef struct {
    uint32_t token;
    uint8_t status;
    int64_t status_us;
} can_tx_history_t;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_next_token;
static uint32_t s_last_token;
static uint8_t s_last_status;
static int64_t s_last_status_us;
static bool s_last_valid;
static can_tx_history_t s_history[CAN_TX_HISTORY];
static uint8_t s_history_next;

static void history_update_locked(uint32_t token, uint8_t status, int64_t status_us)
{
    for (uint8_t i = 0U; i < CAN_TX_HISTORY; ++i) {
        if (s_history[i].token == token) {
            s_history[i].status = status;
            s_history[i].status_us = status_us;
            return;
        }
    }
    s_history[s_history_next].token = token;
    s_history[s_history_next].status = status;
    s_history[s_history_next].status_us = status_us;
    s_history_next = (uint8_t)((s_history_next + 1U) % CAN_TX_HISTORY);
}

uint32_t can_tx_send(uint8_t channel, bool extended, bool remote, uint32_t can_id,
                     uint8_t dlc, const uint8_t data[8], esp_err_t *error)
{
    esp_err_t err = ESP_OK;
    if (channel != 1U && channel != 2U) {
        err = ESP_ERR_INVALID_ARG;
    } else if (dlc > 8U) {
        err = ESP_ERR_INVALID_ARG;
    } else if ((!extended && can_id > 0x7FFU) || (extended && can_id > 0x1FFFFFFFU)) {
        err = ESP_ERR_INVALID_ARG;
    } else if (remote && data != NULL) {
        for (uint8_t i = 0U; i < 8U; ++i) {
            if (data[i] != 0U) {
                err = ESP_ERR_INVALID_ARG;
                break;
            }
        }
    }

    uint32_t token = 0U;
    if (err == ESP_OK) {
        portENTER_CRITICAL(&s_mux);
        token = ++s_next_token;
        if (token == 0U) {
            token = ++s_next_token;
        }
        portEXIT_CRITICAL(&s_mux);

        spi_proto_v1_record_t record;
        memset(&record, 0, sizeof(record));
        record.channel = channel;
        record.frame_type = extended ? 1U : 0U;
        record.flags = (uint8_t)(0x02U | (remote ? 0x01U : 0U));
        record.dlc = dlc;
        record.can_id = can_id;
        record.timestamp_us = token;
        if (data != NULL && !remote) {
            memcpy(record.data, data, 8U);
        }
        for (uint8_t i = dlc; i < 8U; ++i) {
            record.data[i] = 0U;
        }
        err = spi_link_send_record(&record);
        if (err == ESP_OK) {
            const int64_t now = esp_timer_get_time();
            portENTER_CRITICAL(&s_mux);
            s_last_token = token;
            s_last_status = 3U; /* queued, awaiting STM32 status */
            s_last_status_us = now;
            s_last_valid = true;
            history_update_locked(token, 3U, now);
            portEXIT_CRITICAL(&s_mux);
        }
    }

    if (error != NULL) {
        *error = err;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "CAN TX rejected: %s", esp_err_to_name(err));
        return 0U;
    }
    return token;
}

void can_tx_on_status(const spi_proto_v1_record_t *record)
{
    if (record == NULL || (record->flags & 0x02U) == 0U) {
        return;
    }
    const uint32_t token = (uint32_t)record->timestamp_us;
    const uint8_t status = record->dlc != 0U ? record->data[0] : 1U;
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    s_last_token = token;
    s_last_status = status;
    s_last_status_us = now;
    s_last_valid = true;
    history_update_locked(token, status, now);
    portEXIT_CRITICAL(&s_mux);
}

bool can_tx_get_status(uint32_t token, can_tx_status_t *status)
{
    if (status == NULL) {
        return false;
    }
    bool valid = false;
    portENTER_CRITICAL(&s_mux);
    if (token == 0U) {
        valid = s_last_valid;
        status->token = s_last_token;
        status->status = s_last_status;
        status->age_ms = valid && s_last_status_us != 0
                             ? (uint32_t)((esp_timer_get_time() - s_last_status_us) / 1000LL)
                             : 0U;
    } else {
        for (uint8_t i = 0U; i < CAN_TX_HISTORY; ++i) {
            if (s_history[i].token == token) {
                valid = true;
                status->token = token;
                status->status = s_history[i].status;
                status->age_ms = s_history[i].status_us != 0
                                     ? (uint32_t)((esp_timer_get_time() - s_history[i].status_us) / 1000LL)
                                     : 0U;
                break;
            }
        }
        if (!valid) {
            status->token = token;
            status->status = 3U;
            status->age_ms = 0U;
        }
    }
    status->valid = valid;
    portEXIT_CRITICAL(&s_mux);
    return valid;
}
