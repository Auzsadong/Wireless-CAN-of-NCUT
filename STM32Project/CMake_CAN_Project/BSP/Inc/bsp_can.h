#ifndef BSP_CAN_H
#define BSP_CAN_H

#include <stdbool.h>
#include <stdint.h>
#include "stm32f4xx_hal.h"

#define BSP_CAN_STATS_MAGIC              0x43414E53UL /* "CANS" */
#define BSP_CAN_STATS_VERSION            1U
#define BSP_CAN_FILTER_SPLIT_BANK        14U
#define BSP_CAN_RX_RING_SIZE             256U
#define BSP_CAN_LOOPBACK_STATUS_NOT_RUN  0U
#define BSP_CAN_LOOPBACK_STATUS_RUNNING  1U
#define BSP_CAN_LOOPBACK_STATUS_PASS     2U
#define BSP_CAN_LOOPBACK_STATUS_FAIL     3U
#define BSP_CAN_TX_EVENT_QUEUE_SIZE      32U
#define BSP_CAN_TX_TIMEOUT_MS            100U

typedef enum
{
    BSP_CAN_CHANNEL_1 = 1U,
    BSP_CAN_CHANNEL_2 = 2U
} BSP_CAN_Channel_t;

typedef enum
{
    BSP_CAN_MODE_LISTEN_ONLY = 1U,
    BSP_CAN_MODE_LOOPBACK_TEST = 2U,
    BSP_CAN_MODE_NORMAL = 3U /* Only selectable from the gated bench test API. */
} BSP_CAN_Mode_t;

typedef enum
{
    BSP_CAN_TX_RESULT_ACK = 0U,     /* frame was acknowledged on the bus */
    BSP_CAN_TX_RESULT_ERROR = 1U,   /* bus/protocol error or no ACK */
    BSP_CAN_TX_RESULT_BUSY = 2U,    /* no free TX mailbox */
    BSP_CAN_TX_RESULT_QUEUED = 3U,  /* accepted, waiting for completion */
    BSP_CAN_TX_RESULT_TIMEOUT = 4U  /* no completion within 100 ms */
} BSP_CAN_TxResult_t;

typedef struct
{
    uint32_t token;
    uint8_t channel;
    uint8_t result;
    uint8_t mailbox;
    uint32_t error_code;
    uint32_t esr;
} BSP_CAN_TxEvent_t;

typedef struct
{
    uint64_t timestamp_us;
    uint32_t id;
    uint8_t channel;
    uint8_t extended;
    uint8_t remote;
    uint8_t dlc;
    uint8_t data[8];
} BSP_CAN_Frame_t;

typedef struct
{
    volatile uint32_t rx_total;
    volatile uint32_t rx_fifo_overrun;
    volatile uint32_t rx_fifo_full_events;
    volatile uint32_t rx_invalid_dlc;
    volatile uint32_t ring_drop;
    volatile uint32_t ring_high_water;
    volatile uint32_t rx_read_errors;
    volatile uint32_t rx_pre_reconfig_drained;
    volatile uint32_t rx_post_start_drained;
    volatile uint32_t reconfig_count;
    volatile uint32_t bus_off_count;
    volatile uint32_t error_events;
    volatile uint32_t last_error_code;
    volatile uint32_t last_esr;
    volatile uint32_t loopback_tx_total;
    volatile uint32_t test_frames_sent;
    volatile uint32_t test_send_busy;
    volatile uint32_t test_send_errors;
    volatile uint32_t tx_ack;
    volatile uint32_t tx_errors;
    volatile uint32_t tx_timeouts;
    volatile uint32_t tx_event_drops;
    volatile uint32_t bitrate;
    volatile uint32_t operating_mode;
    volatile uint64_t last_rx_timestamp_us;
    volatile uint32_t last_rx_id;
    volatile uint32_t last_rx_flags; /* bit 0: extended, bit 1: remote, bits 8..11: DLC */
    volatile uint8_t last_rx_data[8];
} BSP_CAN_ChannelStats_t;

typedef struct
{
    uint32_t magic;
    uint32_t version;
    volatile uint32_t init_status; /* 0=not run, 1=ready, 2=failed */
    volatile uint32_t filter_split_bank;
    volatile uint32_t loopback_test_status;
    volatile uint32_t loopback_cases_passed;
    volatile uint32_t loopback_cases_failed;
    volatile uint32_t bitrate_loopback_pass_mask; /* bit 0=125k, bit 1=250k, bit 2=500k */
    volatile uint32_t ring_stress_status; /* 0=not run, 1=pass, 2=fail */
    BSP_CAN_ChannelStats_t channel[2];
} BSP_CAN_Stats_t;

extern volatile BSP_CAN_Stats_t g_bsp_can_stats;

HAL_StatusTypeDef BSP_CAN_Init(void);
HAL_StatusTypeDef BSP_CAN_SetListenBitrate(BSP_CAN_Channel_t channel, uint32_t bitrate);
HAL_StatusTypeDef BSP_CAN_SetBitrate(BSP_CAN_Channel_t channel, uint32_t bitrate);
HAL_StatusTypeDef BSP_CAN_EnterNormalMode(void);
HAL_StatusTypeDef BSP_CAN_SendFrame(BSP_CAN_Channel_t channel,
                                    const BSP_CAN_Frame_t *frame);
HAL_StatusTypeDef BSP_CAN_SendFrameWithToken(BSP_CAN_Channel_t channel,
                                             const BSP_CAN_Frame_t *frame,
                                             uint32_t token,
                                             uint8_t *mailbox);
bool BSP_CAN_ReadTxEvent(BSP_CAN_TxEvent_t *event);
void BSP_CAN_PollTxCompletions(void);
HAL_StatusTypeDef BSP_CAN_RunLoopbackSuite(void);
bool BSP_CAN_ReadFrame(BSP_CAN_Channel_t channel, BSP_CAN_Frame_t *frame);
void BSP_CAN_IRQHandler(BSP_CAN_Channel_t channel);

#if defined(BSP_CAN_TX_TEST_ENABLE)
/* Bench-only transmit path. Never compiled into the production image. */
HAL_StatusTypeDef BSP_CAN_TestConfigure(BSP_CAN_Channel_t channel,
                                        BSP_CAN_Mode_t mode,
                                        uint32_t bitrate);
HAL_StatusTypeDef BSP_CAN_TestSend(BSP_CAN_Channel_t channel,
                                   const BSP_CAN_Frame_t *frame);
#endif

#endif /* BSP_CAN_H */
