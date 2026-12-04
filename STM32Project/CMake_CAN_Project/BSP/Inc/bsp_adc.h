#ifndef BSP_ADC_H
#define BSP_ADC_H

#include "stm32f4xx_hal.h"

HAL_StatusTypeDef BSP_ADC_Init(void);
HAL_StatusTypeDef BSP_ADC_ReadVinRaw(uint16_t *raw_value);

#endif /* BSP_ADC_H */
