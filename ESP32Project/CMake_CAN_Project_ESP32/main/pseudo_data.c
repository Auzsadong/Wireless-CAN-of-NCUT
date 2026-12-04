#include "pseudo_data.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "sd_logger.h"
#include "web_stream.h"

static const char *TAG = "pseudo_data";

typedef struct __attribute__((packed)) {
    uint8_t channel;
    uint8_t frame_type;
    uint8_t flags;
    uint8_t dlc;
    uint32_t can_id;
    uint64_t timestamp_us;
    uint8_t data[8];
} pseudo_record_t;

static void emit(uint8_t channel, uint32_t can_id, const uint8_t data[8], uint8_t dlc)
{
    pseudo_record_t record = {
        .channel = channel,
        .frame_type = 0U,
        .flags = 0U,
        .dlc = dlc,
        .can_id = can_id,
        .timestamp_us = (uint64_t)esp_timer_get_time(),
    };
    for (unsigned i = 0U; i < 8U; ++i) {
        record.data[i] = i < dlc ? data[i] : 0U;
    }
    sd_logger_push((const uint8_t *)&record);
    web_stream_push((const uint8_t *)&record);
}

static void put_u16(uint8_t *out, uint16_t value)
{
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
}

static void pseudo_task(void *argument)
{
    (void)argument;
    uint32_t tick = 0U;
    ESP_LOGI(TAG, "synthetic ZC/NW stream started");
    for (;;) {
        const uint32_t phase = tick % 120U;
        const uint32_t triangle = phase < 60U ? phase : 120U - phase;
        const uint32_t rpm = 2600U + triangle * 24U;
        const uint32_t torque = 160U + triangle / 3U;
        const uint32_t voltage = 3800U + (tick % 30U);
        const uint32_t current = 80U + (tick % 12U);
        const uint32_t motor_temp = 48U + (tick % 5U);
        const uint32_t mcu_temp = 43U + (tick % 4U);
        uint8_t d[8];

        /* ZC motor feedback. */
        put_u16(&d[0], (uint16_t)(15000U + rpm));
        put_u16(&d[2], (uint16_t)(5000U + torque));
        put_u16(&d[4], (uint16_t)(800U + current));
        d[6] = 0x33U;
        d[7] = 0U;
        emit(1U, 0x121U, d, 8U);

        d[0] = (uint8_t)(motor_temp + 40U);
        d[1] = (uint8_t)(mcu_temp + 40U);
        put_u16(&d[2], 6000U);
        put_u16(&d[4], 5000U);
        d[6] = 0x33U;
        d[7] = 0U;
        emit(1U, 0x122U, d, 8U);

        put_u16(&d[0], 0x0123U);
        put_u16(&d[2], (uint16_t)(1000U + current));
        put_u16(&d[4], (uint16_t)voltage);
        d[6] = 7U;
        d[7] = 0U;
        emit(1U, 0x123U, d, 8U);

        /* 0x101: torque mode, forward gear, brake toggles every ~2.4 s. */
        d[0] = (uint8_t)(0x08U | 0x10U | (((tick / 24U) & 1U) ? 0x40U : 0U));
        d[1] = 0x0CU;
        d[2] = 0x10U;
        d[3] = 0U;
        put_u16(&d[4], 5200U);
        put_u16(&d[6], 18000U);
        emit(1U, 0x101U, d, 8U);

        d[0] = 1U;
        d[1] = 0U;
        d[2] = 1U;
        d[3] = 0U;
        d[4] = 0U;
        d[5] = 0U;
        d[6] = 0U;
        d[7] = 0U;
        emit(1U, 0x119U, d, 8U);

        d[0] = 1U;
        d[1] = 1U;
        d[2] = 0U;
        d[3] = 0U;
        d[4] = 0U;
        d[5] = 0U;
        d[6] = 0U;
        d[7] = 0U;
        emit(1U, 0x006U, d, 8U);
        emit(1U, 0x102U, (const uint8_t[]){0x11,0x11,0x11,0x11,0x11,0x11,0x11,0x11}, 8U);
        emit(1U, 0x229U, (const uint8_t[]){1U,2U,0U,0U,0U,0U,0U,0U}, 8U);

        /* ZC BMS summary. */
        put_u16(&d[0], (uint16_t)voltage);
        d[2] = (uint8_t)current;
        d[3] = (uint8_t)motor_temp;
        put_u16(&d[4], 362U);
        put_u16(&d[6], 358U);
        emit(1U, 0x201U, d, 8U);

        /* NW BMS summary. */
        put_u16(&d[0], (uint16_t)voltage);
        d[2] = (uint8_t)current;
        d[3] = (uint8_t)motor_temp;
        put_u16(&d[4], 362U);
        put_u16(&d[6], 358U);
        emit(2U, 0x005U, d, 8U);

        d[0] = 1U;
        d[1] = 1U;
        d[2] = 0U;
        d[3] = 0U;
        d[4] = 0U;
        d[5] = 0U;
        d[6] = 0U;
        d[7] = 0U;
        emit(2U, 0x006U, d, 8U);
        emit(2U, 0x00BU, (const uint8_t[]){0,0,0,0,0,0,0,0}, 8U);
        emit(2U, 0x300U, (const uint8_t[]){0,0,0,0,0xF0,0x0F,0xFF,0}, 8U);

        if ((tick % 10U) == 0U) {
            for (uint32_t index = 0U; index < 96U; index += 4U) {
                const uint32_t board = index / 24U;
                const uint32_t group = (index % 24U) / 4U;
                put_u16(&d[0], (uint16_t)(35800U + index * 3U));
                put_u16(&d[2], (uint16_t)(35810U + index * 3U));
                put_u16(&d[4], (uint16_t)(35790U + index * 3U));
                put_u16(&d[6], (uint16_t)(35820U + index * 3U));
                emit(2U, 0x100U + group * 0x10U + board, d, 8U);
            }
            for (uint32_t board = 0U; board < 4U; ++board) {
                d[0] = 1U;
                d[1] = (uint8_t)(48U + board);
                d[2] = (uint8_t)(42U + board);
                d[3] = 2U;
                d[4] = 3U;
                d[5] = 0xE8U;
                d[6] = 0x80U;
                d[7] = 0U;
                emit(2U, 0x10U + board, d, 8U);
                d[0] = (uint8_t)(42U + board);
                d[1] = (uint8_t)(43U + board);
                d[2] = (uint8_t)(44U + board);
                d[3] = (uint8_t)(45U + board);
                d[4] = (uint8_t)(46U + board);
                d[5] = (uint8_t)(47U + board);
                d[6] = (uint8_t)(48U + board);
                d[7] = (uint8_t)(49U + board);
                emit(2U, 0x200U + board, d, 8U);
                emit(2U, 0x210U + board, d, 8U);
            }
        }

        ++tick;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

esp_err_t pseudo_data_start(TaskHandle_t *task_handle)
{
    if (task_handle != NULL) {
        *task_handle = NULL;
    }
    TaskHandle_t task = NULL;
    const BaseType_t created = xTaskCreate(
        pseudo_task, "pseudo_data", 4096, NULL, 3, &task);
    if (created != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    if (task_handle != NULL) {
        *task_handle = task;
    }
    return ESP_OK;
}
