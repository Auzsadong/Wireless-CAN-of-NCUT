#include "bsp_gpio.h"

static void BSP_GPIO_ConfigOutput(GPIO_TypeDef *port, uint32_t pin_mask)
{
    GPIO_InitTypeDef init = {0};
    init.Pin = pin_mask;
    init.Mode = GPIO_MODE_OUTPUT_PP;
    init.Pull = GPIO_NOPULL;
    init.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(port, &init);
}

HAL_StatusTypeDef BSP_GPIO_Init(void)
{
    GPIO_InitTypeDef init = {0};

    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();

    /* Preload safe software defaults before changing the pins to output mode.
     * CS high assumes active-low SPI chip select; STM_NOTIFY low is conservative.
     */
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_4, GPIO_PIN_SET);
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_1, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_7 | GPIO_PIN_8 | GPIO_PIN_9, GPIO_PIN_RESET);

    BSP_GPIO_ConfigOutput(GPIOA, GPIO_PIN_4); /* Manual SPI1 CS */

    init.Pin = GPIO_PIN_5 | GPIO_PIN_6 | GPIO_PIN_7;
    init.Mode = GPIO_MODE_AF_PP;
    init.Pull = GPIO_NOPULL;
    init.Speed = GPIO_SPEED_FREQ_LOW;
    init.Alternate = GPIO_AF5_SPI1;
    HAL_GPIO_Init(GPIOA, &init);

    init.Pin = GPIO_PIN_0;
    init.Mode = GPIO_MODE_INPUT;
    init.Pull = GPIO_PULLDOWN; /* Keep ESP_READY inactive while the ESP is unpowered. */
    init.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOB, &init);

    BSP_GPIO_ConfigOutput(GPIOB, GPIO_PIN_1); /* Raw STM_NOTIFY level */
    BSP_GPIO_ConfigOutput(GPIOC, GPIO_PIN_7 | GPIO_PIN_8 | GPIO_PIN_9);

    init.Pin = GPIO_PIN_0;
    init.Mode = GPIO_MODE_ANALOG;
    init.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOA, &init);

    return HAL_OK;
}

static GPIO_TypeDef *BSP_GPIO_LedPort(BSP_Led_t led, uint16_t *pin)
{
    switch (led)
    {
        case BSP_LED_STATUS: *pin = GPIO_PIN_6; return GPIOC;
        case BSP_LED_CAN1:   *pin = GPIO_PIN_7; return GPIOC;
        case BSP_LED_CAN2:   *pin = GPIO_PIN_8; return GPIOC;
        case BSP_LED_FAULT:  *pin = GPIO_PIN_9; return GPIOC;
        default:             *pin = 0U;         return NULL;
    }
}

void BSP_GPIO_SetLed(BSP_Led_t led, bool on)
{
    uint16_t pin;
    GPIO_TypeDef *port = BSP_GPIO_LedPort(led, &pin);
    if (port != NULL)
    {
        /* The schematic shows LED anodes driven from the MCU pins. */
        HAL_GPIO_WritePin(port, pin, on ? GPIO_PIN_SET : GPIO_PIN_RESET);
    }
}

void BSP_GPIO_ToggleLed(BSP_Led_t led)
{
    uint16_t pin;
    GPIO_TypeDef *port = BSP_GPIO_LedPort(led, &pin);
    if (port != NULL)
    {
        HAL_GPIO_TogglePin(port, pin);
    }
}

GPIO_PinState BSP_GPIO_ReadEspReady(void)
{
    return HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_0);
}

void BSP_GPIO_WriteStmNotify(GPIO_PinState level)
{
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_1, level);
}

void BSP_GPIO_WriteSpiCs(GPIO_PinState level)
{
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_4, level);
}
