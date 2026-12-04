#ifndef BSP_SPI_LINK_H
#define BSP_SPI_LINK_H

#include <stdbool.h>
#include <stdint.h>
#include "stm32f4xx_hal.h"

#define BSP_SPI_LINK_STATS_MAGIC       0x53504931UL /* "SPI1" */
#define BSP_SPI_LINK_STATS_VERSION     1U
#define BSP_SPI_PROTOCOL_VERSION       2U
#define BSP_SPI_TRANSACTION_BYTES      4096U
#define BSP_SPI_HEADER_BYTES           32U
#define BSP_SPI_RECORD_BYTES           24U
#define BSP_SPI_MAX_RECORDS_PER_PACKET 169U
#define BSP_SPI_RX_RECORD_QUEUE_SIZE   256U
#define BSP_SPI_TX_RECORD_QUEUE_SIZE   1024U
#define BSP_SPI_SELFTEST_NOT_RUN       0U
#define BSP_SPI_SELFTEST_PASS          1U
#define BSP_SPI_SELFTEST_FAIL          2U

typedef enum
{
    BSP_SPI_PACKET_HELLO = 1U,
    BSP_SPI_PACKET_PING = 2U,
    BSP_SPI_PACKET_DATA = 3U,
    BSP_SPI_PACKET_STATS = 4U,
    BSP_SPI_PACKET_ERROR = 5U
} BSP_SPI_PacketType_t;

typedef struct
{
    uint8_t channel;
    uint8_t frame_type;
    uint8_t flags;
    uint8_t dlc;
    uint32_t can_id;
    uint64_t timestamp_us;
    uint8_t data[8];
} BSP_SPI_Record_t;

typedef struct
{
    uint8_t type;
    uint16_t flags;
    uint32_t session_id;
    uint32_t seq;
    uint32_t ack_session_id;
    uint32_t ack_seq;
    uint16_t payload_len;
    uint16_t record_count;
    uint32_t crc32;
} BSP_SPI_PacketHeader_t;

typedef struct
{
    volatile uint32_t magic;
    volatile uint32_t version;
    volatile uint32_t state;
    volatile uint32_t hardware_enabled;
    volatile uint32_t protocol_selftest_status;
    volatile uint32_t local_session_id;
    volatile uint32_t peer_session_id;
    volatile uint32_t next_tx_seq;
    volatile uint32_t next_rx_seq;
    volatile uint32_t last_rx_seq;
    volatile uint32_t last_ack_session_id;
    volatile uint32_t last_ack_seq;
    volatile uint32_t configured_sclk_hz; /* 0 while hardware gate is off; divider calculation when initialized */
    volatile uint32_t spi_tx_packets;
    volatile uint32_t spi_rx_packets;
    volatile uint32_t spi_rx_accepted_packets;
    volatile uint32_t spi_crc_fail;
    volatile uint32_t spi_invalid_packets;
    volatile uint32_t spi_unknown_flags;
    volatile uint32_t spi_unsupported_type;
    volatile uint32_t spi_padding_fail;
    volatile uint32_t spi_record_fail;
    volatile uint32_t spi_seq_gap;
    volatile uint32_t spi_seq_missing_total;
    volatile uint32_t spi_duplicate;
    volatile uint32_t spi_reordered;
    volatile uint32_t spi_ack_rx;
    volatile uint32_t spi_stale_ack;
    volatile uint32_t spi_ack_too_new;
    volatile uint32_t spi_tx_records;
    volatile uint32_t spi_tx_records_acked;
    volatile uint32_t spi_tx_records_unacked;
    volatile uint32_t spi_tx_queue_drop;
    volatile uint32_t spi_rx_records;
    volatile uint32_t spi_dispatch_drop;
    volatile uint32_t spi_timeout;
    volatile uint32_t spi_ready_timeout;
    volatile uint32_t spi_ready_high_count;
    volatile uint32_t spi_ready_low_timeout;
    volatile uint32_t spi_short_transaction;
    volatile uint32_t spi_recovery_count;
    volatile uint32_t spi_inflight_full;
    volatile uint32_t spi_plan_build_errors;
    volatile uint32_t spi_test_target_transactions;
    volatile uint32_t spi_test_transactions;
    volatile uint32_t spi_test_drain_transactions;
    volatile uint32_t spi_test_records_sent;
    volatile uint32_t spi_test_records_acked;
    volatile uint32_t spi_test_records_unacked;
    volatile uint32_t spi_test_done;
    volatile uint32_t spi_test_pass;
    volatile uint32_t spi_test_rx_records_checked;
    volatile uint32_t spi_test_rx_record_mismatch;
    volatile uint32_t spi_last_tx_crc;
    volatile uint32_t spi_last_rx_crc;
    volatile uint32_t spi_last_ready_level;
    volatile uint32_t spi_last_notify_level;
    volatile uint16_t rx_queue_count;
    volatile uint16_t rx_queue_high_water;
    volatile uint16_t tx_queue_count;
    volatile uint16_t tx_queue_high_water;
    volatile uint16_t tx_reserved_records;
} BSP_SPI_LinkStats_t;

extern volatile BSP_SPI_LinkStats_t g_bsp_spi_link_stats;
/* Elapsed time of the finite SPI diagnostic run (first to last transaction). */
extern volatile uint64_t g_spi_test_elapsed_us;

HAL_StatusTypeDef BSP_SPI_Link_Init(void);
void BSP_SPI_Link_Service(void);
uint8_t BSP_SPI_Link_IsFaulted(void);
void BSP_SPI_IRQHandler(void);
void BSP_SPI_DMA_TX_IRQHandler(void);
void BSP_SPI_DMA_RX_IRQHandler(void);

/* Queue APIs are task-context only. Do not call them from CAN or SPI ISRs. */
HAL_StatusTypeDef BSP_SPI_Link_QueueRecord(const BSP_SPI_Record_t *record);
bool BSP_SPI_Link_ReadRecord(BSP_SPI_Record_t *record);

uint32_t BSP_SPI_Link_CRC32(const uint8_t *data, uint32_t length);
HAL_StatusTypeDef BSP_SPI_Link_EncodePacket(uint8_t *transaction,
                                             const BSP_SPI_PacketHeader_t *header,
                                             const uint8_t *payload);
HAL_StatusTypeDef BSP_SPI_Link_DecodePacket(const uint8_t *transaction,
                                             uint32_t transaction_length,
                                             BSP_SPI_PacketHeader_t *header,
                                             const uint8_t **payload);
HAL_StatusTypeDef BSP_SPI_Link_RunProtocolSelfTests(void);

#endif /* BSP_SPI_LINK_H */
