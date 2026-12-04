#ifndef APP_CAN_TEST_H
#define APP_CAN_TEST_H

#include <stdint.h>

#include "stm32f4xx_hal.h"

/* Bench-only CAN frame source. The whole transmit path is compiled out unless
 * BSP_CAN_TX_TEST_ENABLE is set; production images stay listen-only. */
#define APP_CAN_TEST_MODE_OFF      0U
#define APP_CAN_TEST_MODE_INTERNAL 1U
#define APP_CAN_TEST_MODE_BUS      2U
#define APP_CAN_TEST_MODE_BURST    3U

typedef struct
{
    volatile uint32_t mode;
    volatile uint32_t bitrate;
    volatile uint32_t interval_ms;
    volatile uint32_t frames_sent;
    volatile uint32_t send_busy;
    volatile uint32_t send_errors;
    volatile uint32_t config_errors;
    volatile uint32_t last_seq_can1;
    volatile uint32_t last_seq_can2;
} AppCanTestStats_t;

extern volatile AppCanTestStats_t g_app_can_test;

HAL_StatusTypeDef App_CanTest_Init(void);
void App_CanTest_Poll(void);

#endif /* APP_CAN_TEST_H */
