#ifndef APP_LED_ACTIVITY_H
#define APP_LED_ACTIVITY_H

#include "stm32f4xx_hal.h"

/* PC7 = CAN1_LED, PC8 = CAN2_LED, PC9 = FAULT_LED, all active high. */
void App_LedActivity_Init(void);
void App_LedActivity_Poll(void);

#endif /* APP_LED_ACTIVITY_H */
