#include "bsp_can.h"

#include <string.h>

#include "bsp_time.h"

#define BSP_CAN_DEFAULT_BITRATE       500000U
#define BSP_CAN_TQ_PER_BIT            14U
#define BSP_CAN_RX_TIMEOUT_MS         20U
#define BSP_CAN_NOTIFICATION_MASK     (CAN_IT_RX_FIFO0_MSG_PENDING | CAN_IT_RX_FIFO0_FULL | \
                                       CAN_IT_RX_FIFO0_OVERRUN | CAN_IT_ERROR | \
                                       CAN_IT_ERROR_WARNING | CAN_IT_ERROR_PASSIVE | \
                                       CAN_IT_BUSOFF | CAN_IT_LAST_ERROR_CODE)
#define BSP_CAN_RING_MASK             (BSP_CAN_RX_RING_SIZE - 1U)
#define BSP_CAN_RING_STRESS_FRAMES    300U
#define BSP_CAN_RING_EXPECTED_CAPACITY (BSP_CAN_RX_RING_SIZE - 1U)

typedef struct
{
    BSP_CAN_Frame_t frames[BSP_CAN_RX_RING_SIZE];
    volatile uint16_t write_index;
    volatile uint16_t read_index;
} BSP_CAN_Ring_t;

typedef struct
{
    volatile uint32_t token;
    volatile uint32_t queued_tick;
    volatile uint8_t pending;
} BSP_CAN_TxState_t;

static BSP_CAN_TxState_t s_tx_state[2][3];
static BSP_CAN_TxEvent_t s_tx_events[BSP_CAN_TX_EVENT_QUEUE_SIZE];
static volatile uint16_t s_tx_event_head;
static volatile uint16_t s_tx_event_tail;

volatile BSP_CAN_Stats_t g_bsp_can_stats;

static CAN_HandleTypeDef s_hcan1;
static CAN_HandleTypeDef s_hcan2;
static BSP_CAN_Ring_t s_rx_rings[2];
static uint8_t s_bus_off_latched[2];
static uint64_t s_last_test_timestamp[2];

static void BSP_CAN_RecordRx(CAN_HandleTypeDef *hcan);

static uint32_t BSP_CAN_Index(BSP_CAN_Channel_t channel)
{
    return (channel == BSP_CAN_CHANNEL_2) ? 1U : 0U;
}

static CAN_HandleTypeDef *BSP_CAN_Handle(BSP_CAN_Channel_t channel)
{
    return (channel == BSP_CAN_CHANNEL_2) ? &s_hcan2 : &s_hcan1;
}

static volatile BSP_CAN_ChannelStats_t *BSP_CAN_Stats(BSP_CAN_Channel_t channel)
{
    return &g_bsp_can_stats.channel[BSP_CAN_Index(channel)];
}

static bool BSP_CAN_IsSupportedBitrate(uint32_t bitrate)
{
    return (bitrate == 125000U) || (bitrate == 250000U) ||
           (bitrate == 500000U) || (bitrate == 1000000U);
}

static HAL_StatusTypeDef BSP_CAN_GetPrescaler(uint32_t bitrate, uint32_t *prescaler)
{
    uint32_t pclk1_hz;
    uint32_t divisor;

    if (prescaler == NULL || !BSP_CAN_IsSupportedBitrate(bitrate))
    {
        return HAL_ERROR;
    }

    pclk1_hz = HAL_RCC_GetPCLK1Freq();
    divisor = bitrate * BSP_CAN_TQ_PER_BIT;
    if (pclk1_hz == 0U || (pclk1_hz % divisor) != 0U)
    {
        return HAL_ERROR;
    }

    *prescaler = pclk1_hz / divisor;
    if (*prescaler == 0U || *prescaler > 1024U)
    {
        return HAL_ERROR;
    }

    return HAL_OK;
}

static HAL_StatusTypeDef BSP_CAN_ConfigHandle(CAN_HandleTypeDef *hcan, CAN_TypeDef *instance,
                                              uint32_t mode, uint32_t bitrate)
{
    uint32_t prescaler = 0U;

    if (BSP_CAN_GetPrescaler(bitrate, &prescaler) != HAL_OK)
    {
        return HAL_ERROR;
    }
    hcan->Instance = instance;
    hcan->Init.Prescaler = prescaler;
    hcan->Init.Mode = mode;
    hcan->Init.SyncJumpWidth = CAN_SJW_1TQ;
    hcan->Init.TimeSeg1 = CAN_BS1_11TQ;
    hcan->Init.TimeSeg2 = CAN_BS2_2TQ;
    hcan->Init.TimeTriggeredMode = DISABLE;
    hcan->Init.AutoBusOff = DISABLE;
    hcan->Init.AutoWakeUp = DISABLE;
    hcan->Init.AutoRetransmission = DISABLE;
    hcan->Init.ReceiveFifoLocked = ENABLE;
    hcan->Init.TransmitFifoPriority = ENABLE;
    return HAL_OK;
}

static HAL_StatusTypeDef BSP_CAN_ConfigureFilter(BSP_CAN_Channel_t channel)
{
    CAN_FilterTypeDef filter = {0};

    filter.FilterBank = (channel == BSP_CAN_CHANNEL_1) ? 0U : BSP_CAN_FILTER_SPLIT_BANK;
    filter.FilterMode = CAN_FILTERMODE_IDMASK;
    filter.FilterScale = CAN_FILTERSCALE_32BIT;
    filter.FilterIdHigh = 0U;
    filter.FilterIdLow = 0U;
    filter.FilterMaskIdHigh = 0U;
    filter.FilterMaskIdLow = 0U;
    filter.FilterFIFOAssignment = CAN_FILTER_FIFO0;
    filter.FilterActivation = ENABLE;
    filter.SlaveStartFilterBank = BSP_CAN_FILTER_SPLIT_BANK;

    return HAL_CAN_ConfigFilter(BSP_CAN_Handle(channel), &filter);
}

static HAL_StatusTypeDef BSP_CAN_StartNotifications(CAN_HandleTypeDef *hcan)
{
    if (HAL_CAN_Start(hcan) != HAL_OK)
    {
        return HAL_ERROR;
    }

    /* Frames can arrive between HAL_CAN_Start and notification activation.
     * Drain the 3-deep RX FIFO before enabling the interrupt so the first
     * frames after a bitrate change are not stranded. */
    BSP_CAN_RecordRx(hcan);

    if (HAL_CAN_ActivateNotification(hcan, BSP_CAN_NOTIFICATION_MASK) != HAL_OK)
    {
        (void)HAL_CAN_Stop(hcan);
        return HAL_ERROR;
    }

    return HAL_OK;
}

static HAL_StatusTypeDef BSP_CAN_Transition(BSP_CAN_Channel_t channel,
                                             BSP_CAN_Mode_t mode,
                                             uint32_t bitrate)
{
    CAN_HandleTypeDef *hcan = BSP_CAN_Handle(channel);
    volatile BSP_CAN_ChannelStats_t *stats = BSP_CAN_Stats(channel);
    uint32_t hal_mode;
    uint32_t prescaler;

    if ((mode != BSP_CAN_MODE_LISTEN_ONLY) && (mode != BSP_CAN_MODE_LOOPBACK_TEST) &&
        (mode != BSP_CAN_MODE_NORMAL))
    {
        return HAL_ERROR;
    }
    if (BSP_CAN_GetPrescaler(bitrate, &prescaler) != HAL_OK)
    {
        return HAL_ERROR;
    }

    if (HAL_CAN_GetState(hcan) == HAL_CAN_STATE_LISTENING)
    {
        (void)HAL_CAN_DeactivateNotification(hcan, BSP_CAN_NOTIFICATION_MASK);
        const uint32_t before = stats->rx_total;
        BSP_CAN_RecordRx(hcan);
        stats->rx_pre_reconfig_drained += stats->rx_total - before;
        if (HAL_CAN_Stop(hcan) != HAL_OK)
        {
            return HAL_ERROR;
        }
    }
    else if (HAL_CAN_GetState(hcan) != HAL_CAN_STATE_READY)
    {
        return HAL_ERROR;
    }

    if (mode == BSP_CAN_MODE_LOOPBACK_TEST)
    {
        hal_mode = CAN_MODE_SILENT_LOOPBACK;
    }
    else if (mode == BSP_CAN_MODE_NORMAL)
    {
        hal_mode = CAN_MODE_NORMAL;
    }
    else
    {
        hal_mode = CAN_MODE_SILENT;
    }
    hcan->Init.Mode = hal_mode;
    hcan->Init.Prescaler = prescaler;
    if (HAL_CAN_Init(hcan) != HAL_OK)
    {
        return HAL_ERROR;
    }
    const uint32_t before_start = stats->rx_total;
    if (BSP_CAN_StartNotifications(hcan) != HAL_OK)
    {
        return HAL_ERROR;
    }
    stats->rx_post_start_drained += stats->rx_total - before_start;
    ++stats->reconfig_count;

    stats->operating_mode = (uint32_t)mode;
    stats->bitrate = bitrate;
    s_bus_off_latched[BSP_CAN_Index(channel)] = 0U;
    return HAL_OK;
}

static bool BSP_CAN_RingPush(BSP_CAN_Channel_t channel, const BSP_CAN_Frame_t *frame)
{
    uint32_t index = BSP_CAN_Index(channel);
    BSP_CAN_Ring_t *ring = &s_rx_rings[index];
    uint16_t write_index = ring->write_index;
    uint16_t next_index = (uint16_t)((write_index + 1U) & BSP_CAN_RING_MASK);

    if (next_index == ring->read_index)
    {
        ++BSP_CAN_Stats(channel)->ring_drop;
        return false;
    }

    ring->frames[write_index] = *frame;
    __DMB();
    ring->write_index = next_index;

    {
        uint16_t used = (uint16_t)((next_index - ring->read_index) & BSP_CAN_RING_MASK);
        if (used > BSP_CAN_Stats(channel)->ring_high_water)
        {
            BSP_CAN_Stats(channel)->ring_high_water = used;
        }
    }

    return true;
}

bool BSP_CAN_ReadFrame(BSP_CAN_Channel_t channel, BSP_CAN_Frame_t *frame)
{
    uint32_t index;
    BSP_CAN_Ring_t *ring;
    uint16_t read_index;

    if ((channel != BSP_CAN_CHANNEL_1) && (channel != BSP_CAN_CHANNEL_2))
    {
        return false;
    }
    if (frame == NULL)
    {
        return false;
    }

    index = BSP_CAN_Index(channel);
    ring = &s_rx_rings[index];
    read_index = ring->read_index;
    if (read_index == ring->write_index)
    {
        return false;
    }

    __DMB();
    *frame = ring->frames[read_index];
    __DMB();
    ring->read_index = (uint16_t)((read_index + 1U) & BSP_CAN_RING_MASK);
    return true;
}

static void BSP_CAN_RecordRx(CAN_HandleTypeDef *hcan)
{
    BSP_CAN_Channel_t channel = (hcan->Instance == CAN2) ? BSP_CAN_CHANNEL_2 : BSP_CAN_CHANNEL_1;
    volatile BSP_CAN_ChannelStats_t *stats = BSP_CAN_Stats(channel);

    while (HAL_CAN_GetRxFifoFillLevel(hcan, CAN_RX_FIFO0) > 0U)
    {
        CAN_RxHeaderTypeDef header = {0};
        BSP_CAN_Frame_t frame = {0};
        HAL_StatusTypeDef status = HAL_CAN_GetRxMessage(hcan, CAN_RX_FIFO0, &header, frame.data);

        if (status != HAL_OK)
        {
            ++stats->rx_read_errors;
            return;
        }

        frame.channel = (uint8_t)channel;
        frame.timestamp_us = BSP_Time_GetUs();
        frame.extended = (header.IDE == CAN_ID_EXT) ? 1U : 0U;
        frame.remote = (header.RTR == CAN_RTR_REMOTE) ? 1U : 0U;
        if (header.DLC > 8U)
        {
            ++stats->rx_invalid_dlc;
            frame.dlc = 8U;
        }
        else
        {
            frame.dlc = (uint8_t)header.DLC;
        }
        frame.id = (frame.extended != 0U) ? header.ExtId : header.StdId;

        /* CAN Rx registers contain two words even when DLC is less than 8. */
        for (uint32_t i = (frame.remote != 0U) ? 0U : frame.dlc; i < sizeof(frame.data); ++i)
        {
            frame.data[i] = 0U;
        }

        ++stats->rx_total;
        stats->last_rx_timestamp_us = frame.timestamp_us;
        stats->last_rx_id = frame.id;
        stats->last_rx_flags = ((uint32_t)frame.extended) |
                               (((uint32_t)frame.remote) << 1U) |
                               (((uint32_t)frame.dlc) << 8U);
        for (uint32_t i = 0U; i < sizeof(frame.data); ++i)
        {
            stats->last_rx_data[i] = frame.data[i];
        }
        (void)BSP_CAN_RingPush(channel, &frame);
    }
}

void HAL_CAN_RxFifo0MsgPendingCallback(CAN_HandleTypeDef *hcan)
{
    BSP_CAN_RecordRx(hcan);
}

void HAL_CAN_RxFifo0FullCallback(CAN_HandleTypeDef *hcan)
{
    BSP_CAN_Channel_t channel = (hcan->Instance == CAN2) ? BSP_CAN_CHANNEL_2 : BSP_CAN_CHANNEL_1;
    ++BSP_CAN_Stats(channel)->rx_fifo_full_events;
}

static void BSP_CAN_TxPushEvent(const BSP_CAN_TxEvent_t *event)
{
    if (event == NULL)
    {
        return;
    }
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    const uint16_t next = (uint16_t)((s_tx_event_head + 1U) % BSP_CAN_TX_EVENT_QUEUE_SIZE);
    if (next != s_tx_event_tail)
    {
        s_tx_events[s_tx_event_head] = *event;
        s_tx_event_head = next;
    }
    else
    {
        ++BSP_CAN_Stats((BSP_CAN_Channel_t)event->channel)->tx_event_drops;
    }
    __set_PRIMASK(primask);
}

bool BSP_CAN_ReadTxEvent(BSP_CAN_TxEvent_t *event)
{
    if (event == NULL)
    {
        return false;
    }
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    const bool available = s_tx_event_tail != s_tx_event_head;
    if (available)
    {
        *event = s_tx_events[s_tx_event_tail];
        s_tx_event_tail = (uint16_t)((s_tx_event_tail + 1U) % BSP_CAN_TX_EVENT_QUEUE_SIZE);
    }
    __set_PRIMASK(primask);
    return available;
}

static void BSP_CAN_TxPushPendingResult(BSP_CAN_Channel_t channel,
                                        BSP_CAN_TxResult_t result,
                                        uint32_t error_code,
                                        uint32_t esr)
{
    volatile BSP_CAN_ChannelStats_t *stats = BSP_CAN_Stats(channel);
    for (uint32_t mailbox = 0U; mailbox < 3U; ++mailbox)
    {
        BSP_CAN_TxState_t *state = &s_tx_state[BSP_CAN_Index(channel)][mailbox];
        if (state->pending == 0U || state->token == 0U)
        {
            continue;
        }
        BSP_CAN_TxEvent_t event = {
            .token = state->token,
            .channel = (uint8_t)channel,
            .result = (uint8_t)result,
            .mailbox = (uint8_t)mailbox,
            .error_code = error_code,
            .esr = esr,
        };
        state->pending = 0U;
        state->token = 0U;
        if (result == BSP_CAN_TX_RESULT_ACK)
        {
            ++stats->tx_ack;
        }
        else if (result == BSP_CAN_TX_RESULT_TIMEOUT)
        {
            ++stats->tx_timeouts;
        }
        else
        {
            ++stats->tx_errors;
        }
        BSP_CAN_TxPushEvent(&event);
    }
}

static void BSP_CAN_TxMailboxComplete(CAN_HandleTypeDef *hcan, uint32_t Mailbox)
{
    BSP_CAN_Channel_t channel = (hcan->Instance == CAN2) ? BSP_CAN_CHANNEL_2 : BSP_CAN_CHANNEL_1;
    if (Mailbox >= 3U)
    {
        return;
    }
    BSP_CAN_TxState_t *state = &s_tx_state[BSP_CAN_Index(channel)][Mailbox];
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    BSP_CAN_TxEvent_t event = {
        .token = state->pending != 0U ? state->token : 0U,
        .channel = (uint8_t)channel,
        .result = (uint8_t)BSP_CAN_TX_RESULT_ACK,
        .mailbox = (uint8_t)Mailbox,
    };
    if (state->pending != 0U)
    {
        state->pending = 0U;
        state->token = 0U;
        ++BSP_CAN_Stats(channel)->tx_ack;
    }
    __set_PRIMASK(primask);
    if (event.token != 0U)
    {
        BSP_CAN_TxPushEvent(&event);
    }
}

/* STM32 HAL calls one callback per mailbox, not a single callback with a
 * mailbox argument. These wrappers are the actual ACK path. */
void HAL_CAN_TxMailbox0CompleteCallback(CAN_HandleTypeDef *hcan)
{
    BSP_CAN_TxMailboxComplete(hcan, 0U);
}

void HAL_CAN_TxMailbox1CompleteCallback(CAN_HandleTypeDef *hcan)
{
    BSP_CAN_TxMailboxComplete(hcan, 1U);
}

void HAL_CAN_TxMailbox2CompleteCallback(CAN_HandleTypeDef *hcan)
{
    BSP_CAN_TxMailboxComplete(hcan, 2U);
}

void BSP_CAN_PollTxCompletions(void)
{
    const uint32_t now = HAL_GetTick();
    for (uint32_t i = 0U; i < 2U; ++i)
    {
        const BSP_CAN_Channel_t channel = (i == 0U) ? BSP_CAN_CHANNEL_1 : BSP_CAN_CHANNEL_2;
        CAN_HandleTypeDef *hcan = BSP_CAN_Handle(channel);
        const uint32_t primask = __get_PRIMASK();
        __disable_irq();
        const uint32_t tsr = hcan->Instance->TSR;
        uint32_t clear_tsr = 0U;
        for (uint32_t mailbox = 0U; mailbox < 3U; ++mailbox)
        {
            BSP_CAN_TxState_t *state = &s_tx_state[i][mailbox];
            const uint32_t rqcp = 1U << (mailbox * 8U);
            const uint32_t txok = 1U << (mailbox * 8U + 1U);
            if (state->pending == 0U)
            {
                continue;
            }
            if ((tsr & rqcp) != 0U)
            {
                BSP_CAN_TxEvent_t event = {
                    .token = state->token,
                    .channel = (uint8_t)channel,
                    .result = (uint8_t)(((tsr & txok) != 0U)
                                            ? BSP_CAN_TX_RESULT_ACK
                                            : BSP_CAN_TX_RESULT_ERROR),
                    .mailbox = (uint8_t)mailbox,
                    .error_code = tsr,
                    .esr = hcan->Instance->ESR,
                };
                state->pending = 0U;
                state->token = 0U;
                if (event.result == (uint8_t)BSP_CAN_TX_RESULT_ACK)
                {
                    ++BSP_CAN_Stats(channel)->tx_ack;
                }
                else
                {
                    ++BSP_CAN_Stats(channel)->tx_errors;
                }
                clear_tsr |= rqcp;
                BSP_CAN_TxPushEvent(&event);
            }
            else if ((uint32_t)(now - state->queued_tick) >= BSP_CAN_TX_TIMEOUT_MS)
            {
                BSP_CAN_TxEvent_t event = {
                    .token = state->token,
                    .channel = (uint8_t)channel,
                    .result = (uint8_t)BSP_CAN_TX_RESULT_TIMEOUT,
                    .mailbox = (uint8_t)mailbox,
                    .error_code = tsr,
                    .esr = hcan->Instance->ESR,
                };
                state->pending = 0U;
                state->token = 0U;
                ++BSP_CAN_Stats(channel)->tx_timeouts;
                clear_tsr |= rqcp;
                __set_PRIMASK(primask);
                (void)HAL_CAN_AbortTxRequest(hcan, (uint32_t)1U << mailbox);
                BSP_CAN_TxPushEvent(&event);
                __disable_irq();
            }
        }
        if (clear_tsr != 0U)
        {
            hcan->Instance->TSR = clear_tsr;
        }
        __set_PRIMASK(primask);
    }
}

void HAL_CAN_ErrorCallback(CAN_HandleTypeDef *hcan)
{
    BSP_CAN_Channel_t channel = (hcan->Instance == CAN2) ? BSP_CAN_CHANNEL_2 : BSP_CAN_CHANNEL_1;
    volatile BSP_CAN_ChannelStats_t *stats = BSP_CAN_Stats(channel);
    uint32_t error_code = HAL_CAN_GetError(hcan);
    uint32_t esr = hcan->Instance->ESR;

    ++stats->error_events;
    stats->last_error_code = error_code;
    stats->last_esr = esr;

    if ((error_code & HAL_CAN_ERROR_RX_FOV0) != 0U)
    {
        ++stats->rx_fifo_overrun;
    }
    if ((error_code & HAL_CAN_ERROR_BOF) != 0U)
    {
        uint32_t index = BSP_CAN_Index(channel);
        if (s_bus_off_latched[index] == 0U)
        {
            ++stats->bus_off_count;
            s_bus_off_latched[index] = 1U;
        }
    }
    else if ((esr & CAN_ESR_BOFF) == 0U)
    {
        s_bus_off_latched[BSP_CAN_Index(channel)] = 0U;
    }

    const uint32_t tx_error_mask =
        HAL_CAN_ERROR_BOF | HAL_CAN_ERROR_ACK |
        HAL_CAN_ERROR_TX_TERR0 | HAL_CAN_ERROR_TX_TERR1 | HAL_CAN_ERROR_TX_TERR2 |
        HAL_CAN_ERROR_TX_ALST0 | HAL_CAN_ERROR_TX_ALST1 | HAL_CAN_ERROR_TX_ALST2;
    if ((error_code & tx_error_mask) != 0U)
    {
        BSP_CAN_TxPushPendingResult(channel, BSP_CAN_TX_RESULT_ERROR, error_code, esr);
    }

    /* The HAL error code is sticky; this module owns the handle and snapshots it here. */
    hcan->ErrorCode = HAL_CAN_ERROR_NONE;
}

void BSP_CAN_IRQHandler(BSP_CAN_Channel_t channel)
{
    if (channel == BSP_CAN_CHANNEL_1)
    {
        HAL_CAN_IRQHandler(&s_hcan1);
    }
    else if (channel == BSP_CAN_CHANNEL_2)
    {
        HAL_CAN_IRQHandler(&s_hcan2);
    }
}

void HAL_CAN_MspInit(CAN_HandleTypeDef *hcan)
{
    GPIO_InitTypeDef gpio = {0};

    __HAL_RCC_GPIOB_CLK_ENABLE();
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;

    if (hcan->Instance == CAN1)
    {
        __HAL_RCC_CAN1_CLK_ENABLE();
        gpio.Pin = GPIO_PIN_8 | GPIO_PIN_9;
        gpio.Alternate = GPIO_AF9_CAN1;
        HAL_GPIO_Init(GPIOB, &gpio);

        HAL_NVIC_ClearPendingIRQ(CAN1_RX0_IRQn);
        HAL_NVIC_ClearPendingIRQ(CAN1_SCE_IRQn);
        HAL_NVIC_ClearPendingIRQ(CAN1_TX_IRQn);
        HAL_NVIC_SetPriority(CAN1_RX0_IRQn, 6U, 0U);
        HAL_NVIC_SetPriority(CAN1_SCE_IRQn, 6U, 0U);
        HAL_NVIC_SetPriority(CAN1_TX_IRQn, 6U, 0U);
        HAL_NVIC_EnableIRQ(CAN1_RX0_IRQn);
        HAL_NVIC_EnableIRQ(CAN1_SCE_IRQn);
        HAL_NVIC_EnableIRQ(CAN1_TX_IRQn);
    }
    else if (hcan->Instance == CAN2)
    {
        /* CAN2 shares clocks and filter banks with the CAN1 master. */
        __HAL_RCC_CAN1_CLK_ENABLE();
        __HAL_RCC_CAN2_CLK_ENABLE();
        gpio.Pin = GPIO_PIN_5 | GPIO_PIN_6;
        gpio.Alternate = GPIO_AF9_CAN2;
        HAL_GPIO_Init(GPIOB, &gpio);

        HAL_NVIC_ClearPendingIRQ(CAN2_RX0_IRQn);
        HAL_NVIC_ClearPendingIRQ(CAN2_SCE_IRQn);
        HAL_NVIC_ClearPendingIRQ(CAN2_TX_IRQn);
        HAL_NVIC_SetPriority(CAN2_RX0_IRQn, 6U, 0U);
        HAL_NVIC_SetPriority(CAN2_SCE_IRQn, 6U, 0U);
        HAL_NVIC_SetPriority(CAN2_TX_IRQn, 6U, 0U);
        HAL_NVIC_EnableIRQ(CAN2_RX0_IRQn);
        HAL_NVIC_EnableIRQ(CAN2_SCE_IRQn);
        HAL_NVIC_EnableIRQ(CAN2_TX_IRQn);
    }
}

HAL_StatusTypeDef BSP_CAN_Init(void)
{
    g_bsp_can_stats.magic = BSP_CAN_STATS_MAGIC;
    g_bsp_can_stats.version = BSP_CAN_STATS_VERSION;
    g_bsp_can_stats.filter_split_bank = BSP_CAN_FILTER_SPLIT_BANK;

    if ((BSP_CAN_ConfigHandle(&s_hcan1, CAN1, CAN_MODE_SILENT, BSP_CAN_DEFAULT_BITRATE) != HAL_OK) ||
        (BSP_CAN_ConfigHandle(&s_hcan2, CAN2, CAN_MODE_SILENT, BSP_CAN_DEFAULT_BITRATE) != HAL_OK) ||
        (HAL_CAN_Init(&s_hcan1) != HAL_OK) || (HAL_CAN_Init(&s_hcan2) != HAL_OK) ||
        (BSP_CAN_ConfigureFilter(BSP_CAN_CHANNEL_1) != HAL_OK) ||
        (BSP_CAN_ConfigureFilter(BSP_CAN_CHANNEL_2) != HAL_OK) ||
        (BSP_CAN_StartNotifications(&s_hcan1) != HAL_OK) ||
        (BSP_CAN_StartNotifications(&s_hcan2) != HAL_OK))
    {
        g_bsp_can_stats.init_status = 2U;
        return HAL_ERROR;
    }

    g_bsp_can_stats.channel[0].bitrate = BSP_CAN_DEFAULT_BITRATE;
    g_bsp_can_stats.channel[1].bitrate = BSP_CAN_DEFAULT_BITRATE;
    g_bsp_can_stats.channel[0].operating_mode = BSP_CAN_MODE_LISTEN_ONLY;
    g_bsp_can_stats.channel[1].operating_mode = BSP_CAN_MODE_LISTEN_ONLY;
    g_bsp_can_stats.init_status = 1U;
    return HAL_OK;
}

HAL_StatusTypeDef BSP_CAN_SetListenBitrate(BSP_CAN_Channel_t channel, uint32_t bitrate)
{
    if ((channel != BSP_CAN_CHANNEL_1) && (channel != BSP_CAN_CHANNEL_2))
    {
        return HAL_ERROR;
    }
    if (BSP_CAN_Stats(channel)->operating_mode != BSP_CAN_MODE_LISTEN_ONLY)
    {
        return HAL_ERROR;
    }
    return BSP_CAN_Transition(channel, BSP_CAN_MODE_LISTEN_ONLY, bitrate);
}

HAL_StatusTypeDef BSP_CAN_SetBitrate(BSP_CAN_Channel_t channel, uint32_t bitrate)
{
    if ((channel != BSP_CAN_CHANNEL_1) && (channel != BSP_CAN_CHANNEL_2))
    {
        return HAL_ERROR;
    }
    if (!BSP_CAN_IsSupportedBitrate(bitrate))
    {
        return HAL_ERROR;
    }
    /* Applying the already-active listen-only bitrate must not stop/start the
     * controller: that would discard the first frames for no reason. */
    if (BSP_CAN_Stats(channel)->operating_mode == BSP_CAN_MODE_LISTEN_ONLY &&
        BSP_CAN_Stats(channel)->bitrate == bitrate)
    {
        return HAL_OK;
    }
    /* A web bitrate change is an explicit reconfiguration; return the channel
     * to listen-only first so a pending normal-mode TX cannot corrupt it. */
    return BSP_CAN_Transition(channel, BSP_CAN_MODE_LISTEN_ONLY, bitrate);
}

static HAL_StatusTypeDef BSP_CAN_SendLoopbackFrame(BSP_CAN_Channel_t channel,
                                                    const BSP_CAN_Frame_t *frame)
{
    CAN_TxHeaderTypeDef header = {0};
    CAN_HandleTypeDef *hcan = BSP_CAN_Handle(channel);
    uint32_t mailbox = 0U;
    uint32_t start_tick;

    if (BSP_CAN_Stats(channel)->operating_mode != BSP_CAN_MODE_LOOPBACK_TEST)
    {
        return HAL_ERROR;
    }

    start_tick = HAL_GetTick();
    while (HAL_CAN_GetTxMailboxesFreeLevel(hcan) == 0U)
    {
        if ((uint32_t)(HAL_GetTick() - start_tick) >= BSP_CAN_RX_TIMEOUT_MS)
        {
            return HAL_TIMEOUT;
        }
        HAL_Delay(1U);
    }

    if (frame->extended != 0U)
    {
        header.ExtId = frame->id;
        header.IDE = CAN_ID_EXT;
    }
    else
    {
        header.StdId = frame->id;
        header.IDE = CAN_ID_STD;
    }
    header.RTR = (frame->remote != 0U) ? CAN_RTR_REMOTE : CAN_RTR_DATA;
    header.DLC = frame->dlc;
    header.TransmitGlobalTime = DISABLE;

    if (HAL_CAN_AddTxMessage(hcan, &header, (uint8_t *)frame->data, &mailbox) != HAL_OK)
    {
        return HAL_ERROR;
    }

    ++BSP_CAN_Stats(channel)->loopback_tx_total;
    return HAL_OK;
}

static HAL_StatusTypeDef BSP_CAN_WaitForRxCount(BSP_CAN_Channel_t channel,
                                                 uint32_t target_count,
                                                 uint32_t timeout_ms)
{
    uint32_t start_tick = HAL_GetTick();

    while (BSP_CAN_Stats(channel)->rx_total < target_count)
    {
        if ((uint32_t)(HAL_GetTick() - start_tick) >= timeout_ms)
        {
            return HAL_TIMEOUT;
        }
        HAL_Delay(1U);
    }

    return HAL_OK;
}

static bool BSP_CAN_FrameMatches(const BSP_CAN_Frame_t *received,
                                  const BSP_CAN_Frame_t *expected,
                                  BSP_CAN_Channel_t channel)
{
    uint32_t index = BSP_CAN_Index(channel);

    if (received->timestamp_us == 0U || received->channel != (uint8_t)channel ||
        received->id != expected->id || received->extended != expected->extended ||
        received->remote != expected->remote || received->dlc != expected->dlc)
    {
        return false;
    }
    if (received->timestamp_us < s_last_test_timestamp[index])
    {
        return false;
    }
    if (received->dlc > 0U && memcmp(received->data, expected->data, received->dlc) != 0)
    {
        return false;
    }

    s_last_test_timestamp[index] = received->timestamp_us;
    return true;
}

static HAL_StatusTypeDef BSP_CAN_SendAndCheck(BSP_CAN_Channel_t channel,
                                               const BSP_CAN_Frame_t *expected)
{
    BSP_CAN_Frame_t received = {0};
    uint32_t target_rx_total = BSP_CAN_Stats(channel)->rx_total + 1U;

    if (BSP_CAN_SendLoopbackFrame(channel, expected) != HAL_OK ||
        BSP_CAN_WaitForRxCount(channel, target_rx_total, BSP_CAN_RX_TIMEOUT_MS) != HAL_OK ||
        !BSP_CAN_ReadFrame(channel, &received) ||
        !BSP_CAN_FrameMatches(&received, expected, channel))
    {
        ++g_bsp_can_stats.loopback_cases_failed;
        return HAL_ERROR;
    }

    ++g_bsp_can_stats.loopback_cases_passed;
    return HAL_OK;
}

static HAL_StatusTypeDef BSP_CAN_RunRingStress(BSP_CAN_Channel_t channel)
{
    volatile BSP_CAN_ChannelStats_t *stats = BSP_CAN_Stats(channel);
    uint32_t rx_before = stats->rx_total;
    uint32_t drop_before = stats->ring_drop;
    uint32_t overrun_before = stats->rx_fifo_overrun;
    uint32_t i;
    BSP_CAN_Frame_t tx = {0};
    BSP_CAN_Frame_t rx = {0};
    bool valid = true;

    g_bsp_can_stats.ring_stress_status = 3U;
    tx.id = 0x6A0U;
    tx.dlc = 8U;
    for (i = 0U; i < BSP_CAN_RING_STRESS_FRAMES; ++i)
    {
        uint32_t target = stats->rx_total + 1U;
        tx.data[0] = (uint8_t)(i & 0xFFU);
        tx.data[1] = (uint8_t)((i >> 8U) & 0xFFU);
        tx.data[2] = (uint8_t)(i ^ 0x5AU);
        tx.data[3] = (uint8_t)(i ^ 0xA5U);
        tx.data[4] = 0x12U;
        tx.data[5] = 0x34U;
        tx.data[6] = 0x56U;
        tx.data[7] = 0x78U;

        if (BSP_CAN_SendLoopbackFrame(channel, &tx) != HAL_OK ||
            BSP_CAN_WaitForRxCount(channel, target, BSP_CAN_RX_TIMEOUT_MS) != HAL_OK)
        {
            valid = false;
            break;
        }
    }

    if ((stats->rx_total - rx_before) != BSP_CAN_RING_STRESS_FRAMES ||
        (stats->ring_drop - drop_before) != (BSP_CAN_RING_STRESS_FRAMES - BSP_CAN_RING_EXPECTED_CAPACITY) ||
        stats->rx_fifo_overrun != overrun_before)
    {
        valid = false;
    }

    for (i = 0U; i < BSP_CAN_RING_EXPECTED_CAPACITY; ++i)
    {
        uint16_t sequence;
        if (!BSP_CAN_ReadFrame(channel, &rx))
        {
            valid = false;
            break;
        }
        sequence = (uint16_t)rx.data[0] | ((uint16_t)rx.data[1] << 8U);
        if (rx.id != tx.id || rx.dlc != 8U || sequence != (uint16_t)i ||
            rx.channel != (uint8_t)channel)
        {
            valid = false;
        }
    }

    while (BSP_CAN_ReadFrame(channel, &rx))
    {
        /* Drain any frames left after a failed stress run. */
    }

    g_bsp_can_stats.ring_stress_status = valid ? 1U : 2U;
    return valid ? HAL_OK : HAL_ERROR;
}

static HAL_StatusTypeDef BSP_CAN_RunSingleChannelSuite(BSP_CAN_Channel_t channel)
{
    static const BSP_CAN_Frame_t cases[] =
    {
        {.id = 0x123U, .extended = 0U, .remote = 0U, .dlc = 0U, .data = {0U}},
        {.id = 0x321U, .extended = 0U, .remote = 0U, .dlc = 8U,
         .data = {0x00U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U, 0x77U}},
        {.id = 0x18DAF110U, .extended = 1U, .remote = 0U, .dlc = 0U, .data = {0U}},
        {.id = 0x18DAF111U, .extended = 1U, .remote = 0U, .dlc = 8U,
         .data = {0xA5U, 0x5AU, 0x00U, 0xFFU, 0x10U, 0x20U, 0x30U, 0x40U}}
    };
    uint32_t i;
    HAL_StatusTypeDef result = HAL_OK;
    uint32_t bitrate = BSP_CAN_Stats(channel)->bitrate;

    if (BSP_CAN_Transition(channel, BSP_CAN_MODE_LOOPBACK_TEST, bitrate) != HAL_OK)
    {
        result = HAL_ERROR;
    }
    else
    {
        for (i = 0U; i < (sizeof(cases) / sizeof(cases[0])); ++i)
        {
            if (BSP_CAN_SendAndCheck(channel, &cases[i]) != HAL_OK)
            {
                result = HAL_ERROR;
                break;
            }
        }
        if (result == HAL_OK && channel == BSP_CAN_CHANNEL_1 &&
            BSP_CAN_RunRingStress(channel) != HAL_OK)
        {
            result = HAL_ERROR;
        }
    }

    if (BSP_CAN_Transition(channel, BSP_CAN_MODE_LISTEN_ONLY, bitrate) != HAL_OK)
    {
        result = HAL_ERROR;
    }
    return result;
}

static HAL_StatusTypeDef BSP_CAN_RunDualChannelSuite(void)
{
    BSP_CAN_Frame_t can1_expected = {0};
    BSP_CAN_Frame_t can2_expected = {0};
    BSP_CAN_Frame_t can1_received = {0};
    BSP_CAN_Frame_t can2_received = {0};
    uint32_t can1_target;
    uint32_t can2_target;
    HAL_StatusTypeDef result = HAL_OK;

    can1_expected.id = 0x555U;
    can1_expected.dlc = 4U;
    can1_expected.data[0] = 0xC1U;
    can1_expected.data[1] = 0x01U;
    can1_expected.data[2] = 0xA5U;
    can1_expected.data[3] = 0x5AU;
    can2_expected = can1_expected;
    can2_expected.data[0] = 0xC2U;
    can2_expected.data[1] = 0x02U;

    if (BSP_CAN_Transition(BSP_CAN_CHANNEL_1, BSP_CAN_MODE_LOOPBACK_TEST,
                           BSP_CAN_Stats(BSP_CAN_CHANNEL_1)->bitrate) != HAL_OK ||
        BSP_CAN_Transition(BSP_CAN_CHANNEL_2, BSP_CAN_MODE_LOOPBACK_TEST,
                           BSP_CAN_Stats(BSP_CAN_CHANNEL_2)->bitrate) != HAL_OK)
    {
        result = HAL_ERROR;
    }
    else
    {
        can1_target = BSP_CAN_Stats(BSP_CAN_CHANNEL_1)->rx_total + 1U;
        can2_target = BSP_CAN_Stats(BSP_CAN_CHANNEL_2)->rx_total + 1U;
        if (BSP_CAN_SendLoopbackFrame(BSP_CAN_CHANNEL_1, &can1_expected) != HAL_OK ||
            BSP_CAN_SendLoopbackFrame(BSP_CAN_CHANNEL_2, &can2_expected) != HAL_OK ||
            BSP_CAN_WaitForRxCount(BSP_CAN_CHANNEL_1, can1_target, BSP_CAN_RX_TIMEOUT_MS) != HAL_OK ||
            BSP_CAN_WaitForRxCount(BSP_CAN_CHANNEL_2, can2_target, BSP_CAN_RX_TIMEOUT_MS) != HAL_OK ||
            !BSP_CAN_ReadFrame(BSP_CAN_CHANNEL_1, &can1_received) ||
            !BSP_CAN_ReadFrame(BSP_CAN_CHANNEL_2, &can2_received) ||
            !BSP_CAN_FrameMatches(&can1_received, &can1_expected, BSP_CAN_CHANNEL_1) ||
            !BSP_CAN_FrameMatches(&can2_received, &can2_expected, BSP_CAN_CHANNEL_2))
        {
            ++g_bsp_can_stats.loopback_cases_failed;
            result = HAL_ERROR;
        }
        else
        {
            g_bsp_can_stats.loopback_cases_passed += 2U;
        }
    }

    if (BSP_CAN_Transition(BSP_CAN_CHANNEL_1, BSP_CAN_MODE_LISTEN_ONLY,
                           BSP_CAN_Stats(BSP_CAN_CHANNEL_1)->bitrate) != HAL_OK ||
        BSP_CAN_Transition(BSP_CAN_CHANNEL_2, BSP_CAN_MODE_LISTEN_ONLY,
                           BSP_CAN_Stats(BSP_CAN_CHANNEL_2)->bitrate) != HAL_OK)
    {
        result = HAL_ERROR;
    }
    return result;
}

static HAL_StatusTypeDef BSP_CAN_RunBitrateLoopbackSmoke(void)
{
    static const uint32_t bitrates[] = {125000U, 250000U, 500000U};
    uint32_t i;
    HAL_StatusTypeDef result = HAL_OK;
    BSP_CAN_Frame_t can1_expected = {0};
    BSP_CAN_Frame_t can2_expected = {0};

    can1_expected.id = 0x5A5U;
    can1_expected.dlc = 1U;
    can1_expected.data[0] = 0xC1U;
    can2_expected = can1_expected;
    can2_expected.data[0] = 0xC2U;

    for (i = 0U; i < (sizeof(bitrates) / sizeof(bitrates[0])); ++i)
    {
        BSP_CAN_Frame_t can1_received = {0};
        BSP_CAN_Frame_t can2_received = {0};
        uint32_t can1_target;
        uint32_t can2_target;

        if (BSP_CAN_Transition(BSP_CAN_CHANNEL_1, BSP_CAN_MODE_LOOPBACK_TEST, bitrates[i]) != HAL_OK ||
            BSP_CAN_Transition(BSP_CAN_CHANNEL_2, BSP_CAN_MODE_LOOPBACK_TEST, bitrates[i]) != HAL_OK)
        {
            result = HAL_ERROR;
            break;
        }

        can1_target = BSP_CAN_Stats(BSP_CAN_CHANNEL_1)->rx_total + 1U;
        can2_target = BSP_CAN_Stats(BSP_CAN_CHANNEL_2)->rx_total + 1U;
        if (BSP_CAN_SendLoopbackFrame(BSP_CAN_CHANNEL_1, &can1_expected) != HAL_OK ||
            BSP_CAN_SendLoopbackFrame(BSP_CAN_CHANNEL_2, &can2_expected) != HAL_OK ||
            BSP_CAN_WaitForRxCount(BSP_CAN_CHANNEL_1, can1_target, BSP_CAN_RX_TIMEOUT_MS) != HAL_OK ||
            BSP_CAN_WaitForRxCount(BSP_CAN_CHANNEL_2, can2_target, BSP_CAN_RX_TIMEOUT_MS) != HAL_OK ||
            !BSP_CAN_ReadFrame(BSP_CAN_CHANNEL_1, &can1_received) ||
            !BSP_CAN_ReadFrame(BSP_CAN_CHANNEL_2, &can2_received) ||
            !BSP_CAN_FrameMatches(&can1_received, &can1_expected, BSP_CAN_CHANNEL_1) ||
            !BSP_CAN_FrameMatches(&can2_received, &can2_expected, BSP_CAN_CHANNEL_2))
        {
            ++g_bsp_can_stats.loopback_cases_failed;
            result = HAL_ERROR;
            break;
        }

        g_bsp_can_stats.loopback_cases_passed += 2U;
        g_bsp_can_stats.bitrate_loopback_pass_mask |= (1UL << i);
    }

    if (BSP_CAN_Transition(BSP_CAN_CHANNEL_1, BSP_CAN_MODE_LISTEN_ONLY,
                           BSP_CAN_DEFAULT_BITRATE) != HAL_OK ||
        BSP_CAN_Transition(BSP_CAN_CHANNEL_2, BSP_CAN_MODE_LISTEN_ONLY,
                           BSP_CAN_DEFAULT_BITRATE) != HAL_OK)
    {
        result = HAL_ERROR;
    }

    if (g_bsp_can_stats.bitrate_loopback_pass_mask != 0x07U)
    {
        result = HAL_ERROR;
    }
    return result;
}

HAL_StatusTypeDef BSP_CAN_RunLoopbackSuite(void)
{
    HAL_StatusTypeDef can1_result;
    HAL_StatusTypeDef can2_result;
    HAL_StatusTypeDef dual_result;

    if (g_bsp_can_stats.init_status != 1U)
    {
        g_bsp_can_stats.loopback_test_status = BSP_CAN_LOOPBACK_STATUS_FAIL;
        return HAL_ERROR;
    }

    g_bsp_can_stats.loopback_test_status = BSP_CAN_LOOPBACK_STATUS_RUNNING;
    while (BSP_CAN_ReadFrame(BSP_CAN_CHANNEL_1, &(BSP_CAN_Frame_t){0})) { }
    while (BSP_CAN_ReadFrame(BSP_CAN_CHANNEL_2, &(BSP_CAN_Frame_t){0})) { }

    can1_result = BSP_CAN_RunSingleChannelSuite(BSP_CAN_CHANNEL_1);
    can2_result = BSP_CAN_RunSingleChannelSuite(BSP_CAN_CHANNEL_2);
    dual_result = BSP_CAN_RunDualChannelSuite();
    if (BSP_CAN_RunBitrateLoopbackSmoke() != HAL_OK)
    {
        dual_result = HAL_ERROR;
    }

    /* Safety postcondition: both controllers return to listen-only mode. */
    if (BSP_CAN_Stats(BSP_CAN_CHANNEL_1)->operating_mode != BSP_CAN_MODE_LISTEN_ONLY &&
        BSP_CAN_Transition(BSP_CAN_CHANNEL_1, BSP_CAN_MODE_LISTEN_ONLY,
                           BSP_CAN_Stats(BSP_CAN_CHANNEL_1)->bitrate) != HAL_OK)
    {
        can1_result = HAL_ERROR;
    }
    if (BSP_CAN_Stats(BSP_CAN_CHANNEL_2)->operating_mode != BSP_CAN_MODE_LISTEN_ONLY &&
        BSP_CAN_Transition(BSP_CAN_CHANNEL_2, BSP_CAN_MODE_LISTEN_ONLY,
                           BSP_CAN_Stats(BSP_CAN_CHANNEL_2)->bitrate) != HAL_OK)
    {
        can2_result = HAL_ERROR;
    }

    if (can1_result == HAL_OK && can2_result == HAL_OK && dual_result == HAL_OK &&
        g_bsp_can_stats.ring_stress_status == 1U)
    {
        g_bsp_can_stats.loopback_test_status = BSP_CAN_LOOPBACK_STATUS_PASS;
        return HAL_OK;
    }

    g_bsp_can_stats.loopback_test_status = BSP_CAN_LOOPBACK_STATUS_FAIL;
    return HAL_ERROR;
}

HAL_StatusTypeDef BSP_CAN_EnterNormalMode(void)
{
    for (uint32_t i = 0U; i < 2U; ++i)
    {
        const BSP_CAN_Channel_t channel = (i == 0U) ? BSP_CAN_CHANNEL_1 : BSP_CAN_CHANNEL_2;
        volatile BSP_CAN_ChannelStats_t *stats = BSP_CAN_Stats(channel);
        if (stats->operating_mode == (uint32_t)BSP_CAN_MODE_NORMAL)
        {
            continue;
        }
        const uint32_t bitrate = (stats->bitrate != 0U) ? stats->bitrate : BSP_CAN_DEFAULT_BITRATE;
        if (BSP_CAN_Transition(channel, BSP_CAN_MODE_NORMAL, bitrate) != HAL_OK)
        {
            return HAL_ERROR;
        }
    }
    return HAL_OK;
}

HAL_StatusTypeDef BSP_CAN_SendFrameWithToken(BSP_CAN_Channel_t channel,
                                             const BSP_CAN_Frame_t *frame,
                                             uint32_t token,
                                             uint8_t *mailbox_out)
{
    CAN_HandleTypeDef *hcan;
    CAN_TxHeaderTypeDef header = {0};
    volatile BSP_CAN_ChannelStats_t *stats;
    uint32_t mailbox = 0U;

    if ((channel != BSP_CAN_CHANNEL_1) && (channel != BSP_CAN_CHANNEL_2))
    {
        return HAL_ERROR;
    }
    stats = BSP_CAN_Stats(channel);
    if ((frame == NULL) || (frame->dlc > 8U) ||
        ((frame->extended == 0U) && (frame->id > 0x7FFU)) ||
        ((frame->extended != 0U) && (frame->id > 0x1FFFFFFFUL)))
    {
        return HAL_ERROR;
    }

    /* A CAN tool must ACK its own transmission; normal mode also lets the
     * other channel receive the frame in a CAN1<->CAN2 loopback. This changes
     * the box from listen-only to an active bus participant. */
    if (BSP_CAN_EnterNormalMode() != HAL_OK)
    {
        ++stats->test_send_errors;
        return HAL_ERROR;
    }

    hcan = BSP_CAN_Handle(channel);
    if (HAL_CAN_GetTxMailboxesFreeLevel(hcan) == 0U)
    {
        ++stats->test_send_busy;
        return HAL_BUSY;
    }

    if (frame->extended != 0U)
    {
        header.ExtId = frame->id;
        header.IDE = CAN_ID_EXT;
    }
    else
    {
        header.StdId = frame->id;
        header.IDE = CAN_ID_STD;
    }
    header.RTR = (frame->remote != 0U) ? CAN_RTR_REMOTE : CAN_RTR_DATA;
    header.DLC = frame->dlc;
    header.TransmitGlobalTime = DISABLE;

    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    const HAL_StatusTypeDef add_status = HAL_CAN_AddTxMessage(hcan, &header,
                                                              (uint8_t *)frame->data,
                                                              &mailbox);
    /* HAL returns a mailbox bitmask (1/2/4), not an index (0/1/2). */
    uint32_t mailbox_index = 0xFFU;
    if (mailbox == 1U)
    {
        mailbox_index = 0U;
    }
    else if (mailbox == 2U)
    {
        mailbox_index = 1U;
    }
    else if (mailbox == 4U)
    {
        mailbox_index = 2U;
    }
    if (add_status == HAL_OK && token != 0U && mailbox_index < 3U)
    {
        BSP_CAN_TxState_t *state = &s_tx_state[BSP_CAN_Index(channel)][mailbox_index];
        state->token = token;
        state->queued_tick = HAL_GetTick();
        state->pending = 1U;
    }
    __set_PRIMASK(primask);
    if (add_status != HAL_OK)
    {
        ++stats->test_send_errors;
        return HAL_ERROR;
    }
    if (mailbox_index >= 3U)
    {
        ++stats->test_send_errors;
        return HAL_ERROR;
    }
    if (mailbox_out != NULL)
    {
        *mailbox_out = (uint8_t)mailbox_index;
    }
    ++stats->test_frames_sent;
    return HAL_OK;
}

HAL_StatusTypeDef BSP_CAN_SendFrame(BSP_CAN_Channel_t channel,
                                    const BSP_CAN_Frame_t *frame)
{
    return BSP_CAN_SendFrameWithToken(channel, frame, 0U, NULL);
}

#if defined(BSP_CAN_TX_TEST_ENABLE)
HAL_StatusTypeDef BSP_CAN_TestConfigure(BSP_CAN_Channel_t channel,
                                        BSP_CAN_Mode_t mode,
                                        uint32_t bitrate)
{
    if ((channel != BSP_CAN_CHANNEL_1) && (channel != BSP_CAN_CHANNEL_2))
    {
        return HAL_ERROR;
    }
    if ((mode != BSP_CAN_MODE_NORMAL) && (mode != BSP_CAN_MODE_LOOPBACK_TEST) &&
        (mode != BSP_CAN_MODE_LISTEN_ONLY))
    {
        return HAL_ERROR;
    }
    return BSP_CAN_Transition(channel, mode, bitrate);
}

HAL_StatusTypeDef BSP_CAN_TestSend(BSP_CAN_Channel_t channel,
                                   const BSP_CAN_Frame_t *frame)
{
    return BSP_CAN_SendFrame(channel, frame);
}
#endif
