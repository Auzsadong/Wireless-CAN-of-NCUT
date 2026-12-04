#ifndef BSP_GPIO_H
#define BSP_GPIO_H

#include <stdbool.h>
#include "stm32f4xx_hal.h"

typedef enum
{
    BSP_LED_STATUS = 0,
    BSP_LED_CAN1,
    BSP_LED_CAN2,
    BSP_LED_FAULT
} BSP_Led_t;

HAL_StatusTypeDef BSP_GPIO_Init(void);
void BSP_GPIO_SetLed(BSP_Led_t led, bool on);
void BSP_GPIO_ToggleLed(BSP_Led_t led);

/* These handshake/CS APIs use raw pin levels; protocol polarity is not frozen. */
GPIO_PinState BSP_GPIO_ReadEspReady(void);
void BSP_GPIO_WriteStmNotify(GPIO_PinState level);
void BSP_GPIO_WriteSpiCs(GPIO_PinState level);

#endif /* BSP_GPIO_H */
