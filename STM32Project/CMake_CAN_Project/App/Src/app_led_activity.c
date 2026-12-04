#include "app_led_activity.h"

#include <stdint.h>

#include "bsp_can.h"
#include "bsp_gpio.h"
#include "bsp_spi_link.h"

/* Toggle every 20 ms while traffic is present: 25 Hz full blink cycle. */
#define APP_LED_BLINK_HALF_PERIOD_MS 20U
/* Keep blinking for a short time after the last frame so sparse traffic is visible. */
#define APP_LED_ACTIVITY_HOLD_MS     200U

typedef struct
{
    uint32_t last_counter;
    uint32_t active_until_ms;
    uint32_t last_toggle_ms;
    uint8_t on;
} AppLedChannelState_t;

static AppLedChannelState_t s_channel[2];

static uint32_t App_LedActivity_Counter(uint32_t index)
{
    const volatile BSP_CAN_ChannelStats_t *stats = &g_bsp_can_stats.channel[index];

    /* RX is the normal listen-only activity; the other two cover the bench
     * loopback/bus test builds where the channel may only transmit. */
    return stats->rx_total + stats->loopback_tx_total + stats->test_frames_sent;
}

static uint8_t App_LedActivity_Fault(void)
{
    if (g_bsp_can_stats.init_status != 1U)
    {
        return 1U;
    }
    if ((g_bsp_can_stats.channel[0].bus_off_count != 0U) ||
        (g_bsp_can_stats.channel[1].bus_off_count != 0U))
    {
        return 1U;
    }
    if (BSP_SPI_Link_IsFaulted() != 0U)
    {
        return 1U;
    }
    return 0U;
}

void App_LedActivity_Init(void)
{
    uint32_t index;

    BSP_GPIO_SetLed(BSP_LED_CAN1, false);
    BSP_GPIO_SetLed(BSP_LED_CAN2, false);
    BSP_GPIO_SetLed(BSP_LED_FAULT, false);

    for (index = 0U; index < 2U; ++index)
    {
        s_channel[index].last_counter = App_LedActivity_Counter(index);
        s_channel[index].active_until_ms = 0U;
        s_channel[index].last_toggle_ms = HAL_GetTick();
        s_channel[index].on = 0U;
    }
}

static void App_LedActivity_UpdateChannel(uint32_t index, BSP_Led_t led, uint32_t now_ms)
{
    AppLedChannelState_t *state = &s_channel[index];
    uint32_t counter = App_LedActivity_Counter(index);

    if (counter != state->last_counter)
    {
        state->last_counter = counter;
        state->active_until_ms = now_ms + APP_LED_ACTIVITY_HOLD_MS;
    }

    if ((int32_t)(now_ms - state->active_until_ms) < 0)
    {
        if ((uint32_t)(now_ms - state->last_toggle_ms) >= APP_LED_BLINK_HALF_PERIOD_MS)
        {
            state->last_toggle_ms = now_ms;
            state->on = (uint8_t)(state->on == 0U ? 1U : 0U);
            BSP_GPIO_SetLed(led, state->on != 0U);
        }
    }
    else if (state->on != 0U)
    {
        state->on = 0U;
        BSP_GPIO_SetLed(led, false);
    }
}

void App_LedActivity_Poll(void)
{
    uint32_t now_ms = HAL_GetTick();

    App_LedActivity_UpdateChannel(0U, BSP_LED_CAN1, now_ms);
    App_LedActivity_UpdateChannel(1U, BSP_LED_CAN2, now_ms);
    BSP_GPIO_SetLed(BSP_LED_FAULT, App_LedActivity_Fault() != 0U);
}
