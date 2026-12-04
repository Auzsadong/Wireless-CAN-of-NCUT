#ifndef BSP_TIME_H
#define BSP_TIME_H

#include <stdint.h>
#include "stm32f4xx_hal.h"

HAL_StatusTypeDef BSP_Time_Init(void);
uint64_t BSP_Time_GetUs(void);
uint32_t BSP_Time_GetOverflowCount(void);
uint8_t BSP_Time_IsHardwareActive(void);

#endif /* BSP_TIME_H */
