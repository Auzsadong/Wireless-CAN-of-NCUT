#ifndef APP_CAN_SPI_H
#define APP_CAN_SPI_H

#include <stdint.h>

#include "stm32f4xx_hal.h"

/* Maximum CAN frames moved into the SPI TX ring per main-loop pass. */
#define APP_CAN_SPI_PUMP_BUDGET 256U

typedef struct
{
    volatile uint32_t pump_calls;
    volatile uint32_t can1_frames;
    volatile uint32_t can2_frames;
    volatile uint32_t records_queued;
    volatile uint32_t queue_drops;
    volatile uint32_t invalid_frames;
    volatile uint32_t queue_high_water;
    volatile uint32_t last_channel;
    volatile uint32_t last_can_id;
    volatile uint64_t last_timestamp_us;
    volatile uint32_t tx_commands;
    volatile uint32_t tx_sent;
    volatile uint32_t tx_busy;
    volatile uint32_t tx_errors;
    volatile uint32_t tx_ack;
    volatile uint32_t tx_timeouts;
    volatile uint32_t tx_status_drops;
} AppCanSpiStats_t;

extern volatile AppCanSpiStats_t g_app_can_spi_stats;

HAL_StatusTypeDef App_CanSpi_Init(void);
void App_CanSpi_Pump(void);

#endif /* APP_CAN_SPI_H */
