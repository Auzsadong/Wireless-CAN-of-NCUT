#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "stm32f4xx_hal.h"

typedef struct
{
    bool initialized;
    bool valid;
    bool lse_ready;
    bool lsi_fallback;
    uint32_t set_count;
    uint32_t read_count;
    uint32_t error_count;
} BSP_RTC_Status_t;

HAL_StatusTypeDef BSP_RTC_Init(void);
HAL_StatusTypeDef BSP_RTC_SetUnix(uint64_t utc_seconds);
bool BSP_RTC_GetUnix(uint64_t *utc_seconds);
void BSP_RTC_GetStatus(BSP_RTC_Status_t *status);
