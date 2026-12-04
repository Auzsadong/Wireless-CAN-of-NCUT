#include "can_config.h"

#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

#include "spi_link.h"

typedef struct {
    uint32_t bitrate;
    uint8_t status;
    bool valid;
    int64_t status_us;
} channel_state_t;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static channel_state_t s_channel[2] = {
    {500000U, 3U, false, 0},
    {500000U, 3U, false, 0},
};
static uint32_t s_next_token;

static bool valid_bitrate(uint32_t bitrate)
{
    return bitrate == 125000U || bitrate == 250000U ||
           bitrate == 500000U || bitrate == 1000000U;
}

uint32_t can_config_set(uint8_t channel, uint32_t bitrate, esp_err_t *error)
{
    esp_err_t err = ESP_OK;
    if ((channel != 1U && channel != 2U) || !valid_bitrate(bitrate)) {
        err = ESP_ERR_INVALID_ARG;
    }
    uint32_t token = 0U;
    if (err == ESP_OK) {
        portENTER_CRITICAL(&s_mux);
        token = ++s_next_token;
        if (token == 0U) {
            token = ++s_next_token;
        }
        s_channel[channel - 1U].bitrate = bitrate;
        s_channel[channel - 1U].status = 3U;
        s_channel[channel - 1U].valid = true;
        s_channel[channel - 1U].status_us = esp_timer_get_time();
        portEXIT_CRITICAL(&s_mux);

        spi_proto_v1_record_t record;
        memset(&record, 0, sizeof(record));
        record.channel = channel;
        record.frame_type = 1U; /* bitrate can exceed the 11-bit standard ID range */
        record.flags = 0x06U;
        record.dlc = 0U;
        record.can_id = bitrate;
        record.timestamp_us = token;
        err = spi_link_send_record(&record);
    }
    if (error != NULL) {
        *error = err;
    }
    return err == ESP_OK ? token : 0U;
}

void can_config_on_status(const spi_proto_v1_record_t *record)
{
    if (record == NULL || (record->flags & 0x04U) == 0U ||
        (record->channel != 1U && record->channel != 2U)) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    channel_state_t *state = &s_channel[record->channel - 1U];
    state->bitrate = record->can_id;
    state->status = record->dlc != 0U ? record->data[0] : 1U;
    state->valid = true;
    state->status_us = now;
    portEXIT_CRITICAL(&s_mux);
}

void can_config_invalidate(void)
{
    portENTER_CRITICAL(&s_mux);
    for (uint8_t i = 0U; i < 2U; ++i) {
        s_channel[i].bitrate = 500000U;
        s_channel[i].status = 3U;
        s_channel[i].valid = false;
        s_channel[i].status_us = 0;
    }
    portEXIT_CRITICAL(&s_mux);
}

bool can_config_get(uint8_t channel, can_config_status_t *status)
{
    if (status == NULL || (channel != 1U && channel != 2U)) {
        return false;
    }
    portENTER_CRITICAL(&s_mux);
    const channel_state_t *state = &s_channel[channel - 1U];
    status->valid = state->valid;
    status->status = state->status;
    status->bitrate = state->bitrate;
    status->age_ms = state->valid && state->status_us != 0
                         ? (uint32_t)((esp_timer_get_time() - state->status_us) / 1000LL)
                         : 0U;
    portEXIT_CRITICAL(&s_mux);
    return status->valid;
}
