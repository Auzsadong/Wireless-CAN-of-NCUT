#include "app_can_test.h"

#include <string.h>

#include "bsp_can.h"
#include "bsp_spi_link.h"

#ifndef APP_CAN_TEST_MODE
#define APP_CAN_TEST_MODE 0U
#endif
#ifndef APP_CAN_TEST_BITRATE
#define APP_CAN_TEST_BITRATE 500000U
#endif
#ifndef APP_CAN_TEST_INTERVAL_MS
#define APP_CAN_TEST_INTERVAL_MS 10U
#endif
#ifndef APP_CAN_TEST_BURST_COUNT
#define APP_CAN_TEST_BURST_COUNT 4U
#endif
#ifndef APP_CAN_TEST_BURST_START_DELAY_MS
#define APP_CAN_TEST_BURST_START_DELAY_MS 5000U
#endif

volatile AppCanTestStats_t g_app_can_test;

static uint32_t s_seq[2];
static uint16_t s_run_id;
static uint32_t s_last_ms;
static uint32_t s_burst_start_ms;
static uint8_t s_next_channel = 1U;

static uint32_t App_CanTest_ChannelIndex(BSP_CAN_Channel_t channel)
{
    return (channel == BSP_CAN_CHANNEL_2) ? 1U : 0U;
}

HAL_StatusTypeDef App_CanTest_Init(void)
{
    memset((void *)&g_app_can_test, 0, sizeof(g_app_can_test));
    memset(s_seq, 0, sizeof(s_seq));
    s_last_ms = HAL_GetTick();
    s_burst_start_ms = s_last_ms;
    s_next_channel = 1U;
    g_app_can_test.mode = APP_CAN_TEST_MODE;
    g_app_can_test.bitrate = APP_CAN_TEST_BITRATE;
    g_app_can_test.interval_ms = APP_CAN_TEST_INTERVAL_MS;
    s_run_id = (uint16_t)(g_bsp_spi_link_stats.local_session_id & 0xFFFFU);
    if (s_run_id == 0U)
    {
        s_run_id = 1U;
    }

#if defined(BSP_CAN_TX_TEST_ENABLE)
    if (g_app_can_test.mode == APP_CAN_TEST_MODE_INTERNAL)
    {
        if (BSP_CAN_TestConfigure(BSP_CAN_CHANNEL_1, BSP_CAN_MODE_LOOPBACK_TEST,
                                  g_app_can_test.bitrate) != HAL_OK ||
            BSP_CAN_TestConfigure(BSP_CAN_CHANNEL_2, BSP_CAN_MODE_LOOPBACK_TEST,
                                  g_app_can_test.bitrate) != HAL_OK)
        {
            ++g_app_can_test.config_errors;
            g_app_can_test.mode = APP_CAN_TEST_MODE_OFF;
            return HAL_ERROR;
        }
    }
    else if (g_app_can_test.mode == APP_CAN_TEST_MODE_BUS ||
             g_app_can_test.mode == APP_CAN_TEST_MODE_BURST)
    {
        /* Both controllers normal: one side transmits, the other receives and
         * ACKs. BUS = CAN1 TX, BURST = CAN2 TX. */
        if (BSP_CAN_TestConfigure(BSP_CAN_CHANNEL_2, BSP_CAN_MODE_NORMAL,
                                  g_app_can_test.bitrate) != HAL_OK ||
            BSP_CAN_TestConfigure(BSP_CAN_CHANNEL_1, BSP_CAN_MODE_NORMAL,
                                  g_app_can_test.bitrate) != HAL_OK)
        {
            ++g_app_can_test.config_errors;
            g_app_can_test.mode = APP_CAN_TEST_MODE_OFF;
            (void)BSP_CAN_TestConfigure(BSP_CAN_CHANNEL_1, BSP_CAN_MODE_LISTEN_ONLY,
                                        g_app_can_test.bitrate);
            (void)BSP_CAN_TestConfigure(BSP_CAN_CHANNEL_2, BSP_CAN_MODE_LISTEN_ONLY,
                                        g_app_can_test.bitrate);
            return HAL_ERROR;
        }
    }
    else
    {
        g_app_can_test.mode = APP_CAN_TEST_MODE_OFF;
    }
#else
    if (g_app_can_test.mode != APP_CAN_TEST_MODE_OFF)
    {
        ++g_app_can_test.config_errors;
        g_app_can_test.mode = APP_CAN_TEST_MODE_OFF;
        return HAL_ERROR;
    }
#endif
    return HAL_OK;
}

#if defined(BSP_CAN_TX_TEST_ENABLE)
void App_CanTest_Poll(void)
{
    BSP_CAN_Channel_t channel;
    BSP_CAN_Frame_t frame;
    HAL_StatusTypeDef status;
    uint32_t index;
    uint32_t seq;
    uint32_t interval;
    uint32_t now;

    if (g_app_can_test.mode == APP_CAN_TEST_MODE_OFF)
    {
        return;
    }

    now = HAL_GetTick();
    interval = g_app_can_test.interval_ms;
    if (interval == 0U)
    {
        interval = 1U;
    }
    if (g_app_can_test.mode == APP_CAN_TEST_MODE_BURST &&
        (uint32_t)(now - s_burst_start_ms) < APP_CAN_TEST_BURST_START_DELAY_MS)
    {
        return;
    }
    if ((uint32_t)(now - s_last_ms) < interval)
    {
        return;
    }
    s_last_ms = now;

    if (g_app_can_test.mode == APP_CAN_TEST_MODE_BUS)
    {
        channel = BSP_CAN_CHANNEL_1;
    }
    else if (g_app_can_test.mode == APP_CAN_TEST_MODE_BURST)
    {
        channel = BSP_CAN_CHANNEL_2;
    }
    else
    {
        channel = (s_next_channel == 1U) ? BSP_CAN_CHANNEL_1 : BSP_CAN_CHANNEL_2;
        s_next_channel = (channel == BSP_CAN_CHANNEL_1) ? 2U : 1U;
    }

    const uint32_t repeat = (g_app_can_test.mode == APP_CAN_TEST_MODE_BURST)
                                ? APP_CAN_TEST_BURST_COUNT : 1U;
    index = App_CanTest_ChannelIndex(channel);
    for (uint32_t n = 0U; n < repeat; ++n)
    {
        seq = s_seq[index] & 0xFFFFU;
        memset(&frame, 0, sizeof(frame));
        frame.id = 0x300U + (uint32_t)(channel - 1U);
        frame.extended = 0U;
        frame.remote = 0U;
        frame.dlc = 8U;
        frame.data[0] = (uint8_t)(seq & 0xFFU);
        frame.data[1] = (uint8_t)((seq >> 8U) & 0xFFU);
        frame.data[2] = (uint8_t)(s_run_id & 0xFFU);
        frame.data[3] = (uint8_t)((s_run_id >> 8U) & 0xFFU);
        frame.data[4] = (uint8_t)channel;
        frame.data[5] = 0xA5U;
        frame.data[6] = (uint8_t)g_app_can_test.mode;
        frame.data[7] = (uint8_t)(0x5AU ^ (uint8_t)seq);

        status = BSP_CAN_TestSend(channel, &frame);
        if (status == HAL_OK)
        {
            ++s_seq[index];
            ++g_app_can_test.frames_sent;
            if (channel == BSP_CAN_CHANNEL_1)
            {
                g_app_can_test.last_seq_can1 = seq;
            }
            else
            {
                g_app_can_test.last_seq_can2 = seq;
            }
        }
        else
        {
            if (status == HAL_BUSY)
            {
                ++g_app_can_test.send_busy;
            }
            else
            {
                ++g_app_can_test.send_errors;
            }
            break;
        }
    }
}
#else
void App_CanTest_Poll(void)
{
    /* Production build: no CAN transmit path is compiled in. */
}
#endif
