#include "app_can_spi.h"

#include <string.h>

#include "bsp_can.h"
#include "bsp_spi_link.h"

/* Single-producer/single-consumer hand-off from the CAN rings to the SPI ring.
 * CAN interrupts only push into their own ring; this module runs in the main
 * loop so the SPI service is never re-entered from an ISR. */

volatile AppCanSpiStats_t g_app_can_spi_stats;

static uint8_t s_preferred_channel = 1U;

HAL_StatusTypeDef App_CanSpi_Init(void)
{
    memset((void *)&g_app_can_spi_stats, 0, sizeof(g_app_can_spi_stats));
    s_preferred_channel = 1U;
    return HAL_OK;
}

static uint8_t App_CanSpi_PopFrame(BSP_CAN_Frame_t *frame, BSP_CAN_Channel_t *channel)
{
    BSP_CAN_Channel_t first = (s_preferred_channel == 2U) ? BSP_CAN_CHANNEL_2 : BSP_CAN_CHANNEL_1;
    BSP_CAN_Channel_t second = (first == BSP_CAN_CHANNEL_1) ? BSP_CAN_CHANNEL_2 : BSP_CAN_CHANNEL_1;

    if (BSP_CAN_ReadFrame(first, frame))
    {
        *channel = first;
        s_preferred_channel = (uint8_t)second;
        return 1U;
    }
    if (BSP_CAN_ReadFrame(second, frame))
    {
        *channel = second;
        s_preferred_channel = (uint8_t)first;
        return 1U;
    }
    return 0U;
}

static void App_CanSpi_Forward(const BSP_CAN_Frame_t *frame)
{
    BSP_SPI_Record_t record;
    HAL_StatusTypeDef status;

    memset(&record, 0, sizeof(record));
    record.channel = frame->channel;
    record.frame_type = (uint8_t)((frame->extended != 0U) ? 1U : 0U);
    record.flags = (uint8_t)((frame->remote != 0U) ? 1U : 0U);
    record.dlc = frame->dlc;
    record.can_id = frame->id;
    record.timestamp_us = frame->timestamp_us;
    memcpy(record.data, frame->data, sizeof(record.data));

    status = BSP_SPI_Link_QueueRecord(&record);
    if (status == HAL_OK)
    {
        ++g_app_can_spi_stats.records_queued;
        if (g_bsp_spi_link_stats.tx_queue_count > g_app_can_spi_stats.queue_high_water)
        {
            g_app_can_spi_stats.queue_high_water = g_bsp_spi_link_stats.tx_queue_count;
        }
    }
    else if (status == HAL_BUSY)
    {
        ++g_app_can_spi_stats.queue_drops;
    }
    else
    {
        ++g_app_can_spi_stats.invalid_frames;
    }
}

static void App_CanSpi_QueueTxResult(uint8_t channel, uint32_t token, uint8_t result, uint32_t diag)
{
    BSP_SPI_Record_t status;
    memset(&status, 0, sizeof(status));
    status.channel = channel;
    status.frame_type = 0U;
    status.flags = 0x02U;
    (void)diag;
    status.dlc = 1U;
    status.can_id = 0U;
    status.timestamp_us = token;
    status.data[0] = result;
    if (BSP_SPI_Link_QueueRecord(&status) != HAL_OK)
    {
        ++g_app_can_spi_stats.tx_status_drops;
    }
}

static void App_CanSpi_ServiceTxEvents(void)
{
    BSP_CAN_PollTxCompletions();
    BSP_CAN_TxEvent_t event;
    while (BSP_CAN_ReadTxEvent(&event))
    {
        if (event.token == 0U)
        {
            continue;
        }
        if (event.result == BSP_CAN_TX_RESULT_ACK)
        {
            ++g_app_can_spi_stats.tx_ack;
        }
        else if (event.result == BSP_CAN_TX_RESULT_TIMEOUT)
        {
            ++g_app_can_spi_stats.tx_timeouts;
        }
        else
        {
            ++g_app_can_spi_stats.tx_errors;
        }
        App_CanSpi_QueueTxResult(event.channel, event.token, event.result, event.error_code);
    }
}

static void App_CanSpi_ProcessTxCommands(void)
{
    BSP_SPI_Record_t command;
    uint32_t processed = 0U;

    while (processed < 8U && BSP_SPI_Link_ReadRecord(&command))
    {
        ++processed;
        if ((command.flags & 0x04U) != 0U)
        {
            const uint32_t bitrate = command.can_id;
            const HAL_StatusTypeDef status = BSP_CAN_SetBitrate(
                (command.channel == 2U) ? BSP_CAN_CHANNEL_2 : BSP_CAN_CHANNEL_1,
                bitrate);

            BSP_SPI_Record_t result;
            memset(&result, 0, sizeof(result));
            result.channel = command.channel;
            result.frame_type = 1U;
            result.flags = 0x06U;
            result.dlc = 1U;
            result.can_id = bitrate;
            result.timestamp_us = command.timestamp_us;
            result.data[0] = (status == HAL_OK) ? 0U : 1U;
            if (BSP_SPI_Link_QueueRecord(&result) != HAL_OK)
            {
                ++g_app_can_spi_stats.tx_status_drops;
            }
            continue;
        }
        if ((command.flags & 0x02U) == 0U)
        {
            continue;
        }
        ++g_app_can_spi_stats.tx_commands;

        BSP_CAN_Frame_t frame;
        memset(&frame, 0, sizeof(frame));
        frame.channel = command.channel;
        frame.extended = command.frame_type;
        frame.remote = (uint8_t)(command.flags & 0x01U);
        frame.dlc = command.dlc;
        frame.id = command.can_id;
        memcpy(frame.data, command.data, sizeof(frame.data));

        const HAL_StatusTypeDef status = BSP_CAN_SendFrameWithToken(
            (command.channel == 2U) ? BSP_CAN_CHANNEL_2 : BSP_CAN_CHANNEL_1,
            &frame, (uint32_t)command.timestamp_us, NULL);
        if (status == HAL_OK)
        {
            ++g_app_can_spi_stats.tx_sent;
        }
        else if (status == HAL_BUSY)
        {
            ++g_app_can_spi_stats.tx_busy;
            App_CanSpi_QueueTxResult(command.channel, (uint32_t)command.timestamp_us,
                                     BSP_CAN_TX_RESULT_BUSY, 0U);
        }
        else
        {
            ++g_app_can_spi_stats.tx_errors;
            App_CanSpi_QueueTxResult(command.channel, (uint32_t)command.timestamp_us,
                                     BSP_CAN_TX_RESULT_ERROR, 0U);
        }
    }
}

void App_CanSpi_Pump(void)
{
    uint32_t processed = 0U;
    BSP_CAN_Frame_t frame;
    BSP_CAN_Channel_t channel;

    ++g_app_can_spi_stats.pump_calls;
    App_CanSpi_ServiceTxEvents();
    while (processed < APP_CAN_SPI_PUMP_BUDGET)
    {
        if (App_CanSpi_PopFrame(&frame, &channel) == 0U)
        {
            break;
        }
        if (channel == BSP_CAN_CHANNEL_1)
        {
            ++g_app_can_spi_stats.can1_frames;
        }
        else
        {
            ++g_app_can_spi_stats.can2_frames;
        }
        g_app_can_spi_stats.last_channel = frame.channel;
        g_app_can_spi_stats.last_can_id = frame.id;
        g_app_can_spi_stats.last_timestamp_us = frame.timestamp_us;
        App_CanSpi_Forward(&frame);
        ++processed;
    }
    App_CanSpi_ProcessTxCommands();
}
