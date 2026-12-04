#include "bsp_spi_link.h"

#include <string.h>

#include "bsp_gpio.h"
#include "bsp_rtc.h"
#include "bsp_time.h"

#define BSP_SPI_MAGIC_0                 0x57U
#define BSP_SPI_MAGIC_1                 0x43U
#define BSP_SPI_MAGIC_2                 0x41U
#define BSP_SPI_MAGIC_3                 0x4EU
#define BSP_SPI_FLAG_ACK_VALID          0x0001U
#define BSP_SPI_INFLIGHT_CAPACITY       16U
#define BSP_SPI_INFLIGHT_MASK           (BSP_SPI_INFLIGHT_CAPACITY - 1U)
#define BSP_SPI_READY_TIMEOUT_MS        50U
/* 4096 bytes take about 1.6 ms at the validated 21 MHz SCLK; keep margin. */
#define BSP_SPI_TRANSACTION_TIMEOUT_MS 100U
#define BSP_SPI_PING_INTERVAL_MS        100U

#ifndef BSP_SPI_LINK_PRESCALER
#define BSP_SPI_LINK_PRESCALER          8U
#endif

#ifndef BSP_SPI_LINK_TEST_TRANSACTIONS
#define BSP_SPI_LINK_TEST_TRANSACTIONS  0U
#endif

#if (BSP_SPI_RX_RECORD_QUEUE_SIZE & (BSP_SPI_RX_RECORD_QUEUE_SIZE - 1U)) != 0U
#error "BSP_SPI_RX_RECORD_QUEUE_SIZE must be a power of two"
#endif

#if (BSP_SPI_TX_RECORD_QUEUE_SIZE & (BSP_SPI_TX_RECORD_QUEUE_SIZE - 1U)) != 0U
#error "BSP_SPI_TX_RECORD_QUEUE_SIZE must be a power of two"
#endif

#if (BSP_SPI_INFLIGHT_CAPACITY & (BSP_SPI_INFLIGHT_CAPACITY - 1U)) != 0U
#error "BSP_SPI_INFLIGHT_CAPACITY must be a power of two"
#endif

typedef enum
{
    BSP_SPI_LINK_STATE_OFF = 0U,
    BSP_SPI_LINK_STATE_GATED = 1U,
    BSP_SPI_LINK_STATE_IDLE = 2U,
    BSP_SPI_LINK_STATE_WAIT_READY = 3U,
    BSP_SPI_LINK_STATE_ACTIVE = 4U,
    BSP_SPI_LINK_STATE_TEST_DONE = 5U,
    BSP_SPI_LINK_STATE_ERROR = 6U
} BSP_SPI_LinkState_t;

typedef enum
{
    BSP_SPI_DECODE_OK = 0U,
    BSP_SPI_DECODE_SHORT,
    BSP_SPI_DECODE_MAGIC,
    BSP_SPI_DECODE_VERSION,
    BSP_SPI_DECODE_TYPE,
    BSP_SPI_DECODE_LENGTH,
    BSP_SPI_DECODE_CRC,
    BSP_SPI_DECODE_PADDING
} BSP_SPI_DecodeResult_t;

typedef enum
{
    BSP_SPI_INFLIGHT_QUEUE = 0U,
    BSP_SPI_INFLIGHT_TEST = 1U
} BSP_SPI_InflightSource_t;

typedef struct
{
    BSP_SPI_Record_t *record;
    uint16_t read_index;
    uint16_t write_index;
    uint16_t size;
} BSP_SPI_RecordQueue_t;

typedef struct
{
    uint32_t session_id;
    uint32_t seq;
    uint8_t record_count;
    uint8_t source;
} BSP_SPI_Inflight_t;

typedef struct
{
    uint8_t bytes[BSP_SPI_TRANSACTION_BYTES];
    uint8_t type;
    uint8_t record_count;
    uint8_t source;
    uint8_t is_test;
    uint8_t is_test_drain;
    uint32_t seq;
} BSP_SPI_TxPlan_t;

volatile BSP_SPI_LinkStats_t g_bsp_spi_link_stats;
volatile uint64_t g_spi_test_elapsed_us;
/* Diagnostic split of the per-transaction time (microseconds, accumulated). */
volatile uint32_t g_spi_diag_plan_us;
volatile uint32_t g_spi_diag_ready_wait_us;
volatile uint32_t g_spi_diag_transfer_us;
volatile uint32_t g_spi_diag_post_us;
volatile uint32_t g_spi_diag_count;

static BSP_SPI_Record_t s_rx_records[BSP_SPI_RX_RECORD_QUEUE_SIZE];
static BSP_SPI_Record_t s_tx_records[BSP_SPI_TX_RECORD_QUEUE_SIZE];
static BSP_SPI_RecordQueue_t s_rx_queue;
static BSP_SPI_RecordQueue_t s_tx_queue;
/* Plan payload/record buffers live in .bss: the linker stack is only 1 KiB. */
static BSP_SPI_Record_t s_plan_records[BSP_SPI_MAX_RECORDS_PER_PACKET];
static uint8_t s_plan_payload[BSP_SPI_MAX_RECORDS_PER_PACKET * BSP_SPI_RECORD_BYTES];
static BSP_SPI_Record_t s_decoded_records[BSP_SPI_MAX_RECORDS_PER_PACKET];
static uint8_t s_selftest_transaction[BSP_SPI_TRANSACTION_BYTES];
static uint32_t s_crc_table[256];
static uint8_t s_crc_table_ready;
#if defined(BSP_SPI_LINK_ENABLE)
static BSP_SPI_Inflight_t s_inflight[BSP_SPI_INFLIGHT_CAPACITY];
static uint8_t s_inflight_read;
static uint8_t s_inflight_write;
static uint8_t s_inflight_count;
static uint8_t s_rx_session_initialized;
static uint8_t s_peer_session_changed;
static uint8_t s_rx_ack_valid;
static uint8_t s_tx_ack_valid;
static uint8_t s_wait_ready_low;
static uint8_t s_test_drain_sent;
static uint8_t s_test_failed;
static uint64_t s_test_first_us;
static uint8_t s_rng_initialized;
static uint8_t s_hardware_active;
static uint32_t s_last_tx_ms;
static uint32_t s_time_token;
static uint8_t s_time_action;
static uint8_t s_time_status;
static uint8_t s_time_reply_pending;
static uint32_t s_test_record_serial;
static BSP_SPI_TxPlan_t s_tx_plan __attribute__((aligned(4)));
static uint8_t s_rx_transaction[BSP_SPI_TRANSACTION_BYTES] __attribute__((aligned(4)));
static SPI_HandleTypeDef s_hspi1;
static DMA_HandleTypeDef s_hdma_spi1_tx;
static DMA_HandleTypeDef s_hdma_spi1_rx;
static RNG_HandleTypeDef s_hrng;
#endif
static uint16_t s_tx_reserved_records;

static uint16_t BSP_SPI_ReadU16(const uint8_t *src)
{
    return (uint16_t)((uint16_t)src[0] | ((uint16_t)src[1] << 8));
}

static uint32_t BSP_SPI_ReadU32(const uint8_t *src)
{
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

static uint64_t BSP_SPI_ReadU64(const uint8_t *src)
{
    return (uint64_t)BSP_SPI_ReadU32(src) |
           ((uint64_t)BSP_SPI_ReadU32(&src[4]) << 32);
}

static void BSP_SPI_WriteU16(uint8_t *dst, uint16_t value)
{
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)(value >> 8);
}

static void BSP_SPI_WriteU32(uint8_t *dst, uint32_t value)
{
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)(value >> 8);
    dst[2] = (uint8_t)(value >> 16);
    dst[3] = (uint8_t)(value >> 24);
}

static void BSP_SPI_WriteU64(uint8_t *dst, uint64_t value)
{
    BSP_SPI_WriteU32(dst, (uint32_t)value);
    BSP_SPI_WriteU32(&dst[4], (uint32_t)(value >> 32));
}

static void BSP_SPI_InitCrcTable(void)
{
    uint32_t i;
    uint32_t bit;
    uint32_t value;

    for (i = 0U; i < 256U; ++i)
    {
        value = i;
        for (bit = 0U; bit < 8U; ++bit)
        {
            value = ((value & 1U) != 0U) ? ((value >> 1) ^ 0xEDB88320UL) : (value >> 1);
        }
        s_crc_table[i] = value;
    }
    s_crc_table_ready = 1U;
}

static uint32_t BSP_SPI_CrcUpdate(uint32_t crc, const uint8_t *data, uint32_t length)
{
    uint32_t i;

    if (s_crc_table_ready != 0U)
    {
        for (i = 0U; i < length; ++i)
        {
            crc = s_crc_table[(crc ^ data[i]) & 0xFFU] ^ (crc >> 8);
        }
        return crc;
    }
    for (i = 0U; i < length; ++i)
    {
        uint32_t bit;
        crc ^= data[i];
        for (bit = 0U; bit < 8U; ++bit)
        {
            crc = ((crc & 1U) != 0U) ? ((crc >> 1) ^ 0xEDB88320UL) : (crc >> 1);
        }
    }
    return crc;
}

uint32_t BSP_SPI_Link_CRC32(const uint8_t *data, uint32_t length)
{
    if (data == NULL && length != 0U)
    {
        return 0U;
    }
    return BSP_SPI_CrcUpdate(0xFFFFFFFFUL, data, length) ^ 0xFFFFFFFFUL;
}

static uint32_t BSP_SPI_PacketCrc(const uint8_t *transaction, uint16_t payload_len)
{
    uint32_t crc = 0xFFFFFFFFUL;

    crc = BSP_SPI_CrcUpdate(crc, transaction, 28U);
    crc = BSP_SPI_CrcUpdate(crc, &transaction[BSP_SPI_HEADER_BYTES], payload_len);
    return crc ^ 0xFFFFFFFFUL;
}

static uint8_t BSP_SPI_IsKnownType(uint8_t type)
{
    return (uint8_t)(type >= BSP_SPI_PACKET_HELLO && type <= BSP_SPI_PACKET_ERROR);
}

HAL_StatusTypeDef BSP_SPI_Link_EncodePacket(uint8_t *transaction,
                                             const BSP_SPI_PacketHeader_t *header,
                                             const uint8_t *payload)
{
    uint32_t crc;

    if (transaction == NULL || header == NULL || header->session_id == 0U ||
        !BSP_SPI_IsKnownType(header->type) ||
        (header->flags & (uint16_t)~BSP_SPI_FLAG_ACK_VALID) != 0U ||
        header->payload_len > (BSP_SPI_TRANSACTION_BYTES - BSP_SPI_HEADER_BYTES) ||
        (header->payload_len != 0U && payload == NULL))
    {
        return HAL_ERROR;
    }
    if ((header->type == BSP_SPI_PACKET_HELLO &&
         (header->payload_len != 0U || header->record_count != 0U)) ||
        (header->type == BSP_SPI_PACKET_PING &&
         !((header->payload_len == 0U || header->payload_len == 16U) &&
           header->record_count == 0U)) ||
        (header->type == BSP_SPI_PACKET_DATA &&
         (header->record_count > BSP_SPI_MAX_RECORDS_PER_PACKET ||
          header->payload_len != (uint16_t)(header->record_count * BSP_SPI_RECORD_BYTES))) ||
        ((header->type == BSP_SPI_PACKET_STATS || header->type == BSP_SPI_PACKET_ERROR) &&
         header->record_count != 0U))
    {
        return HAL_ERROR;
    }

    memset(transaction, 0, BSP_SPI_TRANSACTION_BYTES);
    transaction[0] = BSP_SPI_MAGIC_0;
    transaction[1] = BSP_SPI_MAGIC_1;
    transaction[2] = BSP_SPI_MAGIC_2;
    transaction[3] = BSP_SPI_MAGIC_3;
    transaction[4] = BSP_SPI_PROTOCOL_VERSION;
    transaction[5] = header->type;
    BSP_SPI_WriteU16(&transaction[6], header->flags);
    BSP_SPI_WriteU32(&transaction[8], header->session_id);
    BSP_SPI_WriteU32(&transaction[12], header->seq);
    BSP_SPI_WriteU32(&transaction[16],
                     ((header->flags & BSP_SPI_FLAG_ACK_VALID) != 0U) ? header->ack_session_id : 0U);
    BSP_SPI_WriteU32(&transaction[20],
                     ((header->flags & BSP_SPI_FLAG_ACK_VALID) != 0U) ? header->ack_seq : 0U);
    BSP_SPI_WriteU16(&transaction[24], header->payload_len);
    BSP_SPI_WriteU16(&transaction[26], header->record_count);
    if (header->payload_len != 0U)
    {
        memcpy(&transaction[BSP_SPI_HEADER_BYTES], payload, header->payload_len);
    }
    crc = BSP_SPI_PacketCrc(transaction, header->payload_len);
    BSP_SPI_WriteU32(&transaction[28], crc);
    return HAL_OK;
}

static BSP_SPI_DecodeResult_t BSP_SPI_DecodeInternal(const uint8_t *transaction,
                                                       uint32_t transaction_length,
                                                       BSP_SPI_PacketHeader_t *header,
                                                       const uint8_t **payload)
{
    uint32_t i;
    uint32_t crc;

    if (transaction == NULL || header == NULL || transaction_length != BSP_SPI_TRANSACTION_BYTES)
    {
        return BSP_SPI_DECODE_SHORT;
    }
    if (transaction[0] != BSP_SPI_MAGIC_0 || transaction[1] != BSP_SPI_MAGIC_1 ||
        transaction[2] != BSP_SPI_MAGIC_2 || transaction[3] != BSP_SPI_MAGIC_3)
    {
        return BSP_SPI_DECODE_MAGIC;
    }
    if (transaction[4] != BSP_SPI_PROTOCOL_VERSION)
    {
        return BSP_SPI_DECODE_VERSION;
    }
    if (!BSP_SPI_IsKnownType(transaction[5]))
    {
        return BSP_SPI_DECODE_TYPE;
    }

    header->type = transaction[5];
    header->flags = BSP_SPI_ReadU16(&transaction[6]);
    header->session_id = BSP_SPI_ReadU32(&transaction[8]);
    header->seq = BSP_SPI_ReadU32(&transaction[12]);
    header->ack_session_id = BSP_SPI_ReadU32(&transaction[16]);
    header->ack_seq = BSP_SPI_ReadU32(&transaction[20]);
    header->payload_len = BSP_SPI_ReadU16(&transaction[24]);
    header->record_count = BSP_SPI_ReadU16(&transaction[26]);
    header->crc32 = BSP_SPI_ReadU32(&transaction[28]);

    if (header->session_id == 0U || header->payload_len > (BSP_SPI_TRANSACTION_BYTES - BSP_SPI_HEADER_BYTES) ||
        (header->type == BSP_SPI_PACKET_HELLO &&
         (header->payload_len != 0U || header->record_count != 0U)) ||
        (header->type == BSP_SPI_PACKET_PING &&
         !((header->payload_len == 0U || header->payload_len == 16U) &&
           header->record_count == 0U)) ||
        (header->type == BSP_SPI_PACKET_DATA &&
         (header->record_count > BSP_SPI_MAX_RECORDS_PER_PACKET ||
          header->payload_len != (uint16_t)(header->record_count * BSP_SPI_RECORD_BYTES))) ||
        ((header->type == BSP_SPI_PACKET_STATS || header->type == BSP_SPI_PACKET_ERROR) &&
         header->record_count != 0U))
    {
        return BSP_SPI_DECODE_LENGTH;
    }

    crc = BSP_SPI_PacketCrc(transaction, header->payload_len);
    if (crc != header->crc32)
    {
        return BSP_SPI_DECODE_CRC;
    }
    for (i = BSP_SPI_HEADER_BYTES + header->payload_len; i < BSP_SPI_TRANSACTION_BYTES; ++i)
    {
        if (transaction[i] != 0U)
        {
            return BSP_SPI_DECODE_PADDING;
        }
    }
    if (payload != NULL)
    {
        *payload = &transaction[BSP_SPI_HEADER_BYTES];
    }
    return BSP_SPI_DECODE_OK;
}

HAL_StatusTypeDef BSP_SPI_Link_DecodePacket(const uint8_t *transaction,
                                             uint32_t transaction_length,
                                             BSP_SPI_PacketHeader_t *header,
                                             const uint8_t **payload)
{
    return (BSP_SPI_DecodeInternal(transaction, transaction_length, header, payload) == BSP_SPI_DECODE_OK)
               ? HAL_OK : HAL_ERROR;
}

static uint8_t BSP_SPI_RecordValid(const BSP_SPI_Record_t *record)
{
    uint8_t i;

    if (record == NULL || (record->channel != 1U && record->channel != 2U) ||
        record->frame_type > 1U || (record->flags & (uint8_t)~0x07U) != 0U || record->dlc > 8U)
    {
        return 0U;
    }
    if ((record->frame_type == 0U && record->can_id > 0x7FFU) ||
        (record->frame_type == 1U && record->can_id > 0x1FFFFFFFUL))
    {
        return 0U;
    }
    for (i = 0U; i < 8U; ++i)
    {
        if (((record->flags & 1U) != 0U || i >= record->dlc) && record->data[i] != 0U)
        {
            return 0U;
        }
    }
    return 1U;
}

static void BSP_SPI_EncodeRecord(uint8_t *dst, const BSP_SPI_Record_t *record)
{
    dst[0] = record->channel;
    dst[1] = record->frame_type;
    dst[2] = record->flags;
    dst[3] = record->dlc;
    BSP_SPI_WriteU32(&dst[4], record->can_id);
    BSP_SPI_WriteU64(&dst[8], record->timestamp_us);
    memcpy(&dst[16], record->data, 8U);
}

static uint8_t BSP_SPI_DecodeRecord(BSP_SPI_Record_t *record, const uint8_t *src)
{
    record->channel = src[0];
    record->frame_type = src[1];
    record->flags = src[2];
    record->dlc = src[3];
    record->can_id = BSP_SPI_ReadU32(&src[4]);
    record->timestamp_us = BSP_SPI_ReadU64(&src[8]);
    memcpy(record->data, &src[16], 8U);
    return BSP_SPI_RecordValid(record);
}

static uint16_t BSP_SPI_QueueCount(const BSP_SPI_RecordQueue_t *queue)
{
    return (uint16_t)((queue->write_index - queue->read_index) & (uint16_t)(queue->size - 1U));
}

static void BSP_SPI_UpdateQueueStats(void)
{
    g_bsp_spi_link_stats.rx_queue_count = BSP_SPI_QueueCount(&s_rx_queue);
    g_bsp_spi_link_stats.tx_queue_count = BSP_SPI_QueueCount(&s_tx_queue);
    g_bsp_spi_link_stats.tx_reserved_records = s_tx_reserved_records;
}

HAL_StatusTypeDef BSP_SPI_Link_QueueRecord(const BSP_SPI_Record_t *record)
{
    uint16_t count;
    uint16_t next;

    if (!BSP_SPI_RecordValid(record))
    {
        ++g_bsp_spi_link_stats.spi_record_fail;
        return HAL_ERROR;
    }
    next = (uint16_t)((s_tx_queue.write_index + 1U) & (uint16_t)(s_tx_queue.size - 1U));
    if (next == s_tx_queue.read_index)
    {
        ++g_bsp_spi_link_stats.spi_tx_queue_drop;
        return HAL_BUSY;
    }
    s_tx_queue.record[s_tx_queue.write_index] = *record;
    s_tx_queue.write_index = next;
    count = BSP_SPI_QueueCount(&s_tx_queue);
    if (count > g_bsp_spi_link_stats.tx_queue_high_water)
    {
        g_bsp_spi_link_stats.tx_queue_high_water = count;
    }
    BSP_SPI_UpdateQueueStats();
    return HAL_OK;
}

bool BSP_SPI_Link_ReadRecord(BSP_SPI_Record_t *record)
{
    if (record == NULL || s_rx_queue.read_index == s_rx_queue.write_index)
    {
        return false;
    }
    *record = s_rx_queue.record[s_rx_queue.read_index];
    s_rx_queue.read_index = (uint16_t)((s_rx_queue.read_index + 1U) & (uint16_t)(s_rx_queue.size - 1U));
    BSP_SPI_UpdateQueueStats();
    return true;
}

#if defined(BSP_SPI_LINK_ENABLE)
static void BSP_SPI_ClearInflightAsUnacked(void);

static uint8_t BSP_SPI_QueueRxRecords(const uint8_t *payload, uint16_t record_count)
{
    uint16_t current_count = BSP_SPI_QueueCount(&s_rx_queue);
    uint16_t free_count = (uint16_t)((s_rx_queue.size - 1U) - current_count);
    uint16_t i;

    if (record_count > BSP_SPI_MAX_RECORDS_PER_PACKET || record_count > free_count)
    {
        g_bsp_spi_link_stats.spi_dispatch_drop += record_count;
        return 0U;
    }
    for (i = 0U; i < record_count; ++i)
    {
        if (!BSP_SPI_DecodeRecord(&s_decoded_records[i], &payload[i * BSP_SPI_RECORD_BYTES]))
        {
            ++g_bsp_spi_link_stats.spi_record_fail;
            return 0U;
        }
    }
    for (i = 0U; i < record_count; ++i)
    {
        s_rx_queue.record[s_rx_queue.write_index] = s_decoded_records[i];
        s_rx_queue.write_index = (uint16_t)((s_rx_queue.write_index + 1U) & (uint16_t)(s_rx_queue.size - 1U));
    }
    g_bsp_spi_link_stats.spi_rx_records += record_count;
    current_count = BSP_SPI_QueueCount(&s_rx_queue);
    if (current_count > g_bsp_spi_link_stats.rx_queue_high_water)
    {
        g_bsp_spi_link_stats.rx_queue_high_water = current_count;
    }
    BSP_SPI_UpdateQueueStats();
    return 1U;
}

static uint8_t BSP_SPI_SeqBeforeOrEqual(uint32_t a, uint32_t b)
{
    return (uint8_t)((int32_t)(b - a) >= 0);
}

static void BSP_SPI_PopInflight(void)
{
    s_inflight_read = (uint8_t)((s_inflight_read + 1U) & BSP_SPI_INFLIGHT_MASK);
    --s_inflight_count;
}

static void BSP_SPI_ReleaseInflightRecords(const BSP_SPI_Inflight_t *entry, uint8_t acknowledged)
{
    if (entry->source == BSP_SPI_INFLIGHT_TEST)
    {
        if (acknowledged != 0U)
        {
            g_bsp_spi_link_stats.spi_test_records_acked += entry->record_count;
        }
        else
        {
            g_bsp_spi_link_stats.spi_test_records_unacked += entry->record_count;
        }
    }
    else
    {
        if (acknowledged != 0U)
        {
            g_bsp_spi_link_stats.spi_tx_records_acked += entry->record_count;
        }
        else
        {
            g_bsp_spi_link_stats.spi_tx_records_unacked += entry->record_count;
        }
        s_tx_queue.read_index = (uint16_t)((s_tx_queue.read_index + entry->record_count) & (uint16_t)(s_tx_queue.size - 1U));
        if (s_tx_reserved_records >= entry->record_count)
        {
            s_tx_reserved_records = (uint16_t)(s_tx_reserved_records - entry->record_count);
        }
        else
        {
            s_tx_reserved_records = 0U;
        }
    }
    BSP_SPI_UpdateQueueStats();
}

static void BSP_SPI_ProcessAck(const BSP_SPI_PacketHeader_t *header,
                               uint32_t current_tx_seq,
                               uint8_t ignore_ack)
{
    uint32_t ack_seq;

    if (ignore_ack != 0U || (header->flags & BSP_SPI_FLAG_ACK_VALID) == 0U)
    {
        return;
    }
    ack_seq = header->ack_seq;
    if (header->ack_session_id != g_bsp_spi_link_stats.local_session_id)
    {
        ++g_bsp_spi_link_stats.spi_stale_ack;
        return;
    }
    /* MISO was queued before the current MOSI packet, so it cannot ACK current_tx_seq. */
    if ((int32_t)(current_tx_seq - ack_seq) <= 0)
    {
        ++g_bsp_spi_link_stats.spi_ack_too_new;
        return;
    }
    if (s_tx_ack_valid != 0U && !BSP_SPI_SeqBeforeOrEqual(g_bsp_spi_link_stats.last_ack_seq, ack_seq))
    {
        ++g_bsp_spi_link_stats.spi_stale_ack;
        return;
    }
    if (s_tx_ack_valid == 0U || g_bsp_spi_link_stats.last_ack_seq != ack_seq)
    {
        s_tx_ack_valid = 1U;
        g_bsp_spi_link_stats.last_ack_session_id = header->ack_session_id;
        g_bsp_spi_link_stats.last_ack_seq = ack_seq;
        ++g_bsp_spi_link_stats.spi_ack_rx;
    }

    while (s_inflight_count != 0U)
    {
        BSP_SPI_Inflight_t *entry = &s_inflight[s_inflight_read];
        if (entry->session_id != header->ack_session_id ||
            !BSP_SPI_SeqBeforeOrEqual(entry->seq, ack_seq))
        {
            break;
        }
        BSP_SPI_ReleaseInflightRecords(entry, (entry->seq == ack_seq) ? 1U : 0U);
        BSP_SPI_PopInflight();
    }
}

static uint8_t BSP_SPI_ProcessRxPacket(const uint8_t *transaction, uint32_t current_tx_seq)
{
    BSP_SPI_PacketHeader_t header;
    const uint8_t *payload = NULL;
    BSP_SPI_DecodeResult_t result;
    uint32_t missing_count = 0U;
    uint8_t new_peer_session = 0U;
    uint8_t i;

    result = BSP_SPI_DecodeInternal(transaction, BSP_SPI_TRANSACTION_BYTES, &header, &payload);
    if (result != BSP_SPI_DECODE_OK)
    {
        if (result == BSP_SPI_DECODE_CRC)
        {
            ++g_bsp_spi_link_stats.spi_crc_fail;
        }
        else if (result == BSP_SPI_DECODE_PADDING)
        {
            ++g_bsp_spi_link_stats.spi_padding_fail;
        }
        else if (result == BSP_SPI_DECODE_SHORT)
        {
            ++g_bsp_spi_link_stats.spi_short_transaction;
        }
        else if (result == BSP_SPI_DECODE_TYPE)
        {
            ++g_bsp_spi_link_stats.spi_unsupported_type;
        }
        else
        {
            ++g_bsp_spi_link_stats.spi_invalid_packets;
        }
        return 0U;
    }

    g_bsp_spi_link_stats.spi_last_rx_crc = header.crc32;
    ++g_bsp_spi_link_stats.spi_rx_packets;
    if ((header.flags & (uint16_t)~BSP_SPI_FLAG_ACK_VALID) != 0U)
    {
        ++g_bsp_spi_link_stats.spi_unknown_flags;
    }

    if (header.type > BSP_SPI_PACKET_DATA)
    {
        ++g_bsp_spi_link_stats.spi_unsupported_type;
        return 0U;
    }
    if (header.type == BSP_SPI_PACKET_HELLO)
    {
        if (header.seq != 0U)
        {
            ++g_bsp_spi_link_stats.spi_invalid_packets;
            return 0U;
        }
        if (g_bsp_spi_link_stats.peer_session_id != header.session_id)
        {
            if (g_bsp_spi_link_stats.peer_session_id != 0U)
            {
                ++g_bsp_spi_link_stats.spi_recovery_count;
                s_peer_session_changed = 1U;
                BSP_SPI_ClearInflightAsUnacked();
                s_tx_ack_valid = 0U;
                g_bsp_spi_link_stats.last_ack_session_id = 0U;
                g_bsp_spi_link_stats.last_ack_seq = 0U;
            }
            g_bsp_spi_link_stats.peer_session_id = header.session_id;
            g_bsp_spi_link_stats.next_rx_seq = 0U;
            g_bsp_spi_link_stats.last_rx_seq = 0U;
            s_rx_session_initialized = 0U;
            s_rx_ack_valid = 0U;
            new_peer_session = 1U;
        }
    }
    else if (g_bsp_spi_link_stats.peer_session_id == 0U ||
             g_bsp_spi_link_stats.peer_session_id != header.session_id)
    {
        ++g_bsp_spi_link_stats.spi_invalid_packets;
        return 0U;
    }

    BSP_SPI_ProcessAck(&header, current_tx_seq, new_peer_session);

    if (s_rx_session_initialized != 0U && header.seq == g_bsp_spi_link_stats.last_rx_seq)
    {
        ++g_bsp_spi_link_stats.spi_duplicate;
        return 1U;
    }
    if (s_rx_session_initialized != 0U && header.seq != g_bsp_spi_link_stats.next_rx_seq)
    {
        uint32_t missing = header.seq - g_bsp_spi_link_stats.next_rx_seq;
        if (missing < 0x80000000UL)
        {
            missing_count = missing;
        }
        else
        {
            ++g_bsp_spi_link_stats.spi_reordered;
            return 0U;
        }
    }

    if (header.type == BSP_SPI_PACKET_PING && header.payload_len == 16U)
    {
        s_time_token = BSP_SPI_ReadU32(payload);
        const uint64_t epoch = BSP_SPI_ReadU64(&payload[4]);
        s_time_action = payload[12];
        if (s_time_action == 1U)
        {
            s_time_status = (BSP_RTC_SetUnix(epoch) == HAL_OK) ? 0U : 2U;
            s_time_reply_pending = 1U;
        }
        else
        {
            /* action=2 is the ESP32's per-transaction heartbeat PING. Do not
             * turn it into a time reply: doing so starves DATA planning. */
            uint64_t now = 0U;
            s_time_status = BSP_RTC_GetUnix(&now) ? 0U : 1U;
        }
    }

    if (header.type == BSP_SPI_PACKET_DATA)
    {
        BSP_SPI_Record_t record;
        for (i = 0U; i < header.record_count; ++i)
        {
            if (!BSP_SPI_DecodeRecord(&record, &payload[(uint16_t)i * BSP_SPI_RECORD_BYTES]))
            {
                ++g_bsp_spi_link_stats.spi_record_fail;
                return 0U;
            }
        }
        if (!BSP_SPI_QueueRxRecords(payload, header.record_count))
        {
            return 0U;
        }
    }

    if (missing_count != 0U)
    {
        ++g_bsp_spi_link_stats.spi_seq_gap;
        g_bsp_spi_link_stats.spi_seq_missing_total += missing_count;
    }
    s_rx_session_initialized = 1U;
    g_bsp_spi_link_stats.last_rx_seq = header.seq;
    g_bsp_spi_link_stats.next_rx_seq = header.seq + 1U;
    s_rx_ack_valid = 1U;
    ++g_bsp_spi_link_stats.spi_rx_accepted_packets;
    return 1U;
}

static uint8_t BSP_SPI_AddInflight(uint32_t seq, uint8_t record_count, BSP_SPI_InflightSource_t source)
{
    BSP_SPI_Inflight_t *entry;

    if (record_count == 0U)
    {
        return 1U;
    }
    if (s_inflight_count >= BSP_SPI_INFLIGHT_CAPACITY)
    {
        ++g_bsp_spi_link_stats.spi_inflight_full;
        return 0U;
    }
    entry = &s_inflight[s_inflight_write];
    entry->session_id = g_bsp_spi_link_stats.local_session_id;
    entry->seq = seq;
    entry->record_count = record_count;
    entry->source = (uint8_t)source;
    s_inflight_write = (uint8_t)((s_inflight_write + 1U) & BSP_SPI_INFLIGHT_MASK);
    ++s_inflight_count;
    if (source == BSP_SPI_INFLIGHT_QUEUE)
    {
        s_tx_reserved_records = (uint16_t)(s_tx_reserved_records + record_count);
    }
    BSP_SPI_UpdateQueueStats();
    return 1U;
}

static void BSP_SPI_ClearInflightAsUnacked(void)
{
    while (s_inflight_count != 0U)
    {
        BSP_SPI_Inflight_t *entry = &s_inflight[s_inflight_read];
        BSP_SPI_ReleaseInflightRecords(entry, 0U);
        BSP_SPI_PopInflight();
    }
    s_inflight_read = 0U;
    s_inflight_write = 0U;
    s_tx_reserved_records = 0U;
    BSP_SPI_UpdateQueueStats();
}

static uint8_t BSP_SPI_EncodeRecordBatch(uint8_t *payload,
                                          const BSP_SPI_Record_t *records,
                                          uint8_t count)
{
    uint8_t i;
    if (count > BSP_SPI_MAX_RECORDS_PER_PACKET)
    {
        return 0U;
    }
    for (i = 0U; i < count; ++i)
    {
        if (!BSP_SPI_RecordValid(&records[i]))
        {
            return 0U;
        }
        BSP_SPI_EncodeRecord(&payload[(uint16_t)i * BSP_SPI_RECORD_BYTES], &records[i]);
    }
    return 1U;
}

static void BSP_SPI_MakeTestRecord(BSP_SPI_Record_t *record, uint32_t serial)
{
    uint32_t shape = serial % 9U;
    uint8_t i;

    memset(record, 0, sizeof(*record));
    record->timestamp_us = BSP_Time_GetUs();
    switch (shape)
    {
        case 0U: record->channel = 1U; record->frame_type = 0U; record->can_id = 0x123U; record->dlc = 0U; break;
        case 1U: record->channel = 1U; record->frame_type = 0U; record->can_id = 0x321U; record->dlc = 8U; break;
        case 2U: record->channel = 1U; record->frame_type = 1U; record->can_id = 0x18DAF110UL; record->dlc = 0U; break;
        case 3U: record->channel = 1U; record->frame_type = 1U; record->can_id = 0x18DAF111UL; record->dlc = 8U; break;
        case 4U: record->channel = 2U; record->frame_type = 0U; record->can_id = 0x456U; record->dlc = 0U; break;
        case 5U: record->channel = 2U; record->frame_type = 0U; record->can_id = 0x457U; record->dlc = 8U; break;
        case 6U: record->channel = 2U; record->frame_type = 1U; record->can_id = 0x18DAF120UL; record->dlc = 0U; break;
        case 7U: record->channel = 2U; record->frame_type = 1U; record->can_id = 0x18DAF121UL; record->dlc = 8U; break;
        default: record->channel = 2U; record->frame_type = 0U; record->can_id = 0x55AU; record->dlc = 8U; break;
    }
    if (record->dlc == 8U)
    {
        for (i = 0U; i < 8U; ++i)
        {
            record->data[i] = (uint8_t)((serial * 13U) ^ ((uint32_t)i * 31U + 0x5AU));
        }
    }
}

#if defined(BSP_SPI_LINK_DUPLEX_DIAGNOSTIC)
static void BSP_SPI_DrainDuplexTestRecords(void)
{
    BSP_SPI_Record_t record;
    while (BSP_SPI_Link_ReadRecord(&record))
    {
        uint32_t serial = g_bsp_spi_link_stats.spi_test_rx_records_checked;
        uint8_t expected_channel = (serial & 1U) != 0U ? 2U : 1U;
        uint8_t expected_type = (serial & 2U) != 0U ? 1U : 0U;
        uint32_t expected_id = expected_type != 0U ?
            (0x18DA0000UL | (serial & 0xFFFFU)) :
            (0x500U + (serial % 0x300U));
        uint8_t mismatch = (uint8_t)(record.channel != expected_channel ||
                                      record.frame_type != expected_type ||
                                      record.flags != 0U ||
                                      record.dlc != 8U ||
                                      record.can_id != expected_id ||
                                      record.timestamp_us != serial);
        for (uint8_t i = 0U; i < 8U; ++i)
        {
            uint8_t expected = (uint8_t)((serial * 29U) ^
                                          ((uint32_t)i * 17U + 0xA5U));
            if (record.data[i] != expected)
            {
                mismatch = 1U;
            }
        }
        ++g_bsp_spi_link_stats.spi_test_rx_records_checked;
        g_bsp_spi_link_stats.spi_test_rx_record_mismatch += mismatch;
    }
}
#endif

#if defined(BSP_SPI_LINK_TEST_TRANSACTIONS) && BSP_SPI_LINK_TEST_TRANSACTIONS > 0
/* Discard reset/junction artifacts that happened before the finite test started,
 * so spi_test_pass describes only the measured transaction window. */
static void BSP_SPI_ResetTestWindowCounters(void)
{
    g_bsp_spi_link_stats.spi_crc_fail = 0U;
    g_bsp_spi_link_stats.spi_invalid_packets = 0U;
    g_bsp_spi_link_stats.spi_unknown_flags = 0U;
    g_bsp_spi_link_stats.spi_unsupported_type = 0U;
    g_bsp_spi_link_stats.spi_padding_fail = 0U;
    g_bsp_spi_link_stats.spi_record_fail = 0U;
    g_bsp_spi_link_stats.spi_seq_gap = 0U;
    g_bsp_spi_link_stats.spi_seq_missing_total = 0U;
    g_bsp_spi_link_stats.spi_duplicate = 0U;
    g_bsp_spi_link_stats.spi_reordered = 0U;
    g_bsp_spi_link_stats.spi_timeout = 0U;
    g_bsp_spi_link_stats.spi_ready_timeout = 0U;
    g_bsp_spi_link_stats.spi_ready_low_timeout = 0U;
    g_bsp_spi_link_stats.spi_short_transaction = 0U;
    g_bsp_spi_link_stats.spi_recovery_count = 0U;
    g_bsp_spi_link_stats.spi_inflight_full = 0U;
    g_bsp_spi_link_stats.spi_plan_build_errors = 0U;
    g_bsp_spi_link_stats.spi_tx_queue_drop = 0U;
    g_bsp_spi_link_stats.spi_dispatch_drop = 0U;
}
#endif

static HAL_StatusTypeDef BSP_SPI_BuildTestPlan(BSP_SPI_TxPlan_t *plan)
{
#if defined(BSP_SPI_LINK_TEST_TRANSACTIONS) && BSP_SPI_LINK_TEST_TRANSACTIONS > 0
    BSP_SPI_PacketHeader_t header = {0};
    uint8_t count = 0U;
    uint8_t i;
    uint32_t sent = g_bsp_spi_link_stats.spi_test_transactions;

    plan->is_test = 1U;
    plan->source = BSP_SPI_INFLIGHT_TEST;
    plan->seq = g_bsp_spi_link_stats.next_tx_seq;
    /* The configured target is the full transaction count, including this final ACK drain. */
    if (sent >= (BSP_SPI_LINK_TEST_TRANSACTIONS - 1U))
    {
        if (s_test_drain_sent != 0U)
        {
            return HAL_BUSY;
        }
        plan->type = BSP_SPI_PACKET_PING;
        plan->is_test_drain = 1U;
    }
    else if (sent == 0U)
    {
        BSP_SPI_ResetTestWindowCounters();
        plan->type = BSP_SPI_PACKET_HELLO;
    }
    else if (sent == 1U)
    {
        plan->type = BSP_SPI_PACKET_PING;
    }
    else
    {
        count = (uint8_t)BSP_SPI_MAX_RECORDS_PER_PACKET;
        if (s_inflight_count >= BSP_SPI_INFLIGHT_CAPACITY)
        {
            ++g_bsp_spi_link_stats.spi_inflight_full;
            s_test_failed = 1U;
            count = 0U;
            plan->type = BSP_SPI_PACKET_PING;
        }
        else
        {
            for (i = 0U; i < count; ++i)
            {
                BSP_SPI_MakeTestRecord(&s_plan_records[i], s_test_record_serial + i);
            }
            if (!BSP_SPI_EncodeRecordBatch(s_plan_payload, s_plan_records, count))
            {
                return HAL_ERROR;
            }
            plan->type = BSP_SPI_PACKET_DATA;
            plan->record_count = count;
        }
    }

    header.type = plan->type;
    header.session_id = g_bsp_spi_link_stats.local_session_id;
    header.seq = plan->seq;
    if (s_rx_ack_valid != 0U)
    {
        header.flags |= BSP_SPI_FLAG_ACK_VALID;
        header.ack_session_id = g_bsp_spi_link_stats.peer_session_id;
        header.ack_seq = g_bsp_spi_link_stats.last_rx_seq;
    }
    header.payload_len = (uint16_t)(plan->record_count * BSP_SPI_RECORD_BYTES);
    header.record_count = plan->record_count;
    if (BSP_SPI_Link_EncodePacket(plan->bytes, &header,
                                  (header.payload_len != 0U) ? s_plan_payload : NULL) != HAL_OK)
    {
        return HAL_ERROR;
    }
    plan->seq = header.seq;
    return HAL_OK;
#else
    (void)plan;
    return HAL_BUSY;
#endif
}

#if BSP_SPI_LINK_TEST_TRANSACTIONS == 0U
static void BSP_SPI_PrepareTimePayload(void)
{
    uint64_t rtc_epoch = 0U;
    const uint8_t rtc_valid = BSP_RTC_GetUnix(&rtc_epoch) ? 1U : 0U;
    uint8_t *const payload = s_plan_payload;
    uint8_t time_status = 0U;
    if (!rtc_valid)
    {
        time_status = (s_time_status != 0U) ? s_time_status : 1U;
    }
    else if (s_time_action == 1U && s_time_status == 2U)
    {
        time_status = 2U;
    }
    BSP_SPI_WriteU32(payload, s_time_token);
    BSP_SPI_WriteU64(&payload[4], rtc_valid ? rtc_epoch : 0U);
    payload[12] = (s_time_action == 1U || s_time_action == 2U) ? s_time_action : 2U;
    payload[13] = time_status;
    payload[14] = 0U;
    payload[15] = 0U;
}

static HAL_StatusTypeDef BSP_SPI_BuildQueuedPlan(BSP_SPI_TxPlan_t *plan)
{
    BSP_SPI_PacketHeader_t header = {0};
    uint16_t queue_count = BSP_SPI_QueueCount(&s_tx_queue);
    uint16_t available = (queue_count > s_tx_reserved_records) ?
                         (uint16_t)(queue_count - s_tx_reserved_records) : 0U;
    uint8_t count = 0U;
    uint8_t i;

    plan->is_test = 0U;
    plan->is_test_drain = 0U;
    plan->seq = g_bsp_spi_link_stats.next_tx_seq;
    if (plan->seq == 0U)
    {
        plan->type = BSP_SPI_PACKET_HELLO;
    }
    else if (s_time_reply_pending != 0U)
    {
        plan->type = BSP_SPI_PACKET_PING;
        BSP_SPI_PrepareTimePayload();
        s_time_reply_pending = 0U;
    }
    else if (available != 0U && s_inflight_count < BSP_SPI_INFLIGHT_CAPACITY)
    {
        count = (available > BSP_SPI_MAX_RECORDS_PER_PACKET) ?
                BSP_SPI_MAX_RECORDS_PER_PACKET : (uint8_t)available;
        for (i = 0U; i < count; ++i)
        {
            uint16_t index = (uint16_t)((s_tx_queue.read_index + s_tx_reserved_records + i) & (uint16_t)(s_tx_queue.size - 1U));
            s_plan_records[i] = s_tx_queue.record[index];
        }
        if (!BSP_SPI_EncodeRecordBatch(s_plan_payload, s_plan_records, count))
        {
            return HAL_ERROR;
        }
        plan->type = BSP_SPI_PACKET_DATA;
        plan->record_count = count;
        plan->source = BSP_SPI_INFLIGHT_QUEUE;
    }
    else if ((uint32_t)(HAL_GetTick() - s_last_tx_ms) >= BSP_SPI_PING_INTERVAL_MS)
    {
        plan->type = BSP_SPI_PACKET_PING;
        BSP_SPI_PrepareTimePayload();
    }
    else
    {
        return HAL_BUSY;
    }

    header.type = plan->type;
    header.session_id = g_bsp_spi_link_stats.local_session_id;
    header.seq = plan->seq;
    if (s_rx_ack_valid != 0U)
    {
        header.flags |= BSP_SPI_FLAG_ACK_VALID;
        header.ack_session_id = g_bsp_spi_link_stats.peer_session_id;
        header.ack_seq = g_bsp_spi_link_stats.last_rx_seq;
    }
    header.payload_len = (plan->type == BSP_SPI_PACKET_PING) ? 16U : (uint16_t)(plan->record_count * BSP_SPI_RECORD_BYTES);
    header.record_count = plan->record_count;
    if (BSP_SPI_Link_EncodePacket(plan->bytes, &header,
                                  (header.payload_len != 0U) ? s_plan_payload : NULL) != HAL_OK)
    {
        return HAL_ERROR;
    }
    return HAL_OK;
}
#endif /* BSP_SPI_LINK_TEST_TRANSACTIONS == 0 */
#endif /* BSP_SPI_LINK_ENABLE */

HAL_StatusTypeDef BSP_SPI_Link_RunProtocolSelfTests(void)
{
    static const uint8_t crc_test[] = "123456789";
    static const uint8_t hello_header_expected[32] = {
        0x57U, 0x43U, 0x41U, 0x4EU, 0x02U, 0x01U, 0x00U, 0x00U,
        0x04U, 0x03U, 0x02U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x4BU, 0xDAU, 0xD5U, 0x11U
    };
    uint8_t *const transaction = s_selftest_transaction;
    uint8_t payload[BSP_SPI_RECORD_BYTES];
    BSP_SPI_PacketHeader_t header = {0};
    BSP_SPI_PacketHeader_t decoded = {0};
    BSP_SPI_Record_t record = {0};
    BSP_SPI_Record_t roundtrip = {0};
    const uint8_t *decoded_payload = NULL;

    if (BSP_SPI_Link_CRC32(crc_test, 9U) != 0xCBF43926UL)
    {
        return HAL_ERROR;
    }
    header.type = BSP_SPI_PACKET_HELLO;
    header.session_id = 0x01020304UL;
    header.seq = 0U;
    if (BSP_SPI_Link_EncodePacket(transaction, &header, NULL) != HAL_OK ||
        memcmp(transaction, hello_header_expected, sizeof(hello_header_expected)) != 0 ||
        BSP_SPI_Link_DecodePacket(transaction, BSP_SPI_TRANSACTION_BYTES, &decoded, &decoded_payload) != HAL_OK ||
        decoded.session_id != 0x01020304UL || decoded.seq != 0U || decoded.type != BSP_SPI_PACKET_HELLO)
    {
        return HAL_ERROR;
    }

    record.channel = 2U;
    record.frame_type = 1U;
    record.flags = 0U;
    record.dlc = 8U;
    record.can_id = 0x18DAF110UL;
    record.timestamp_us = 0x1020304050607080ULL;
    record.data[0] = 0xA5U;
    record.data[1] = 0x5AU;
    record.data[2] = 0x00U;
    record.data[3] = 0xFFU;
    record.data[4] = 0x10U;
    record.data[5] = 0x20U;
    record.data[6] = 0x30U;
    record.data[7] = 0x40U;
    if (!BSP_SPI_RecordValid(&record))
    {
        return HAL_ERROR;
    }
    BSP_SPI_EncodeRecord(payload, &record);
    if (!BSP_SPI_DecodeRecord(&roundtrip, payload) ||
        memcmp(&record, &roundtrip, sizeof(record)) != 0)
    {
        return HAL_ERROR;
    }
    transaction[31] ^= 1U;
    if (BSP_SPI_Link_DecodePacket(transaction, BSP_SPI_TRANSACTION_BYTES, &decoded, NULL) == HAL_OK)
    {
        return HAL_ERROR;
    }
    return HAL_OK;
}

#if defined(BSP_SPI_LINK_ENABLE)
static uint32_t BSP_SPI_HAL_BaudPrescaler(void)
{
#if BSP_SPI_LINK_PRESCALER == 2
    return SPI_BAUDRATEPRESCALER_2;
#elif BSP_SPI_LINK_PRESCALER == 4
    return SPI_BAUDRATEPRESCALER_4;
#elif BSP_SPI_LINK_PRESCALER == 8
    return SPI_BAUDRATEPRESCALER_8;
#elif BSP_SPI_LINK_PRESCALER == 16
    return SPI_BAUDRATEPRESCALER_16;
#elif BSP_SPI_LINK_PRESCALER == 32
    return SPI_BAUDRATEPRESCALER_32;
#elif BSP_SPI_LINK_PRESCALER == 64
    return SPI_BAUDRATEPRESCALER_64;
#elif BSP_SPI_LINK_PRESCALER == 128
    return SPI_BAUDRATEPRESCALER_128;
#else
    return SPI_BAUDRATEPRESCALER_256;
#endif
}

static HAL_StatusTypeDef BSP_SPI_InitSessionId(void)
{
    uint32_t random_value = 0U;
    uint8_t attempts;

    if (s_rng_initialized == 0U)
    {
        __HAL_RCC_RNG_CLK_ENABLE();
        s_hrng.Instance = RNG;
        if (HAL_RNG_Init(&s_hrng) != HAL_OK)
        {
            return HAL_ERROR;
        }
        s_rng_initialized = 1U;
    }
    for (attempts = 0U; attempts < 4U; ++attempts)
    {
        if (HAL_RNG_GenerateRandomNumber(&s_hrng, &random_value) != HAL_OK)
        {
            return HAL_ERROR;
        }
        if (random_value != 0U)
        {
            g_bsp_spi_link_stats.local_session_id = random_value;
            return HAL_OK;
        }
    }
    return HAL_ERROR;
}

static HAL_StatusTypeDef BSP_SPI_InitPeripheral(void)
{
    memset(&s_hspi1, 0, sizeof(s_hspi1));
    s_hspi1.Instance = SPI1;
    s_hspi1.Init.Mode = SPI_MODE_MASTER;
    s_hspi1.Init.Direction = SPI_DIRECTION_2LINES;
    s_hspi1.Init.DataSize = SPI_DATASIZE_8BIT;
    s_hspi1.Init.CLKPolarity = SPI_POLARITY_LOW;
    s_hspi1.Init.CLKPhase = SPI_PHASE_1EDGE;
    s_hspi1.Init.NSS = SPI_NSS_SOFT;
    s_hspi1.Init.BaudRatePrescaler = BSP_SPI_HAL_BaudPrescaler();
    s_hspi1.Init.FirstBit = SPI_FIRSTBIT_MSB;
    s_hspi1.Init.TIMode = SPI_TIMODE_DISABLE;
    s_hspi1.Init.CRCCalculation = SPI_CRCCALCULATION_DISABLE;
    s_hspi1.Init.CRCPolynomial = 7U;
    __HAL_RCC_SPI1_CLK_ENABLE();
    if (HAL_SPI_Init(&s_hspi1) != HAL_OK)
    {
        return HAL_ERROR;
    }

    /* SPI1 TX = DMA2 Stream3 Channel3, RX = DMA2 Stream0 Channel3 (F405). */
    __HAL_RCC_DMA2_CLK_ENABLE();

    memset(&s_hdma_spi1_tx, 0, sizeof(s_hdma_spi1_tx));
    s_hdma_spi1_tx.Instance = DMA2_Stream3;
    s_hdma_spi1_tx.Init.Channel = DMA_CHANNEL_3;
    s_hdma_spi1_tx.Init.Direction = DMA_MEMORY_TO_PERIPH;
    s_hdma_spi1_tx.Init.PeriphInc = DMA_PINC_DISABLE;
    s_hdma_spi1_tx.Init.MemInc = DMA_MINC_ENABLE;
    s_hdma_spi1_tx.Init.PeriphDataAlignment = DMA_PDATAALIGN_BYTE;
    s_hdma_spi1_tx.Init.MemDataAlignment = DMA_MDATAALIGN_BYTE;
    s_hdma_spi1_tx.Init.Mode = DMA_NORMAL;
    s_hdma_spi1_tx.Init.Priority = DMA_PRIORITY_HIGH;
    s_hdma_spi1_tx.Init.FIFOMode = DMA_FIFOMODE_DISABLE;
    if (HAL_DMA_Init(&s_hdma_spi1_tx) != HAL_OK)
    {
        return HAL_ERROR;
    }
    __HAL_LINKDMA(&s_hspi1, hdmatx, s_hdma_spi1_tx);

    memset(&s_hdma_spi1_rx, 0, sizeof(s_hdma_spi1_rx));
    s_hdma_spi1_rx.Instance = DMA2_Stream0;
    s_hdma_spi1_rx.Init.Channel = DMA_CHANNEL_3;
    s_hdma_spi1_rx.Init.Direction = DMA_PERIPH_TO_MEMORY;
    s_hdma_spi1_rx.Init.PeriphInc = DMA_PINC_DISABLE;
    s_hdma_spi1_rx.Init.MemInc = DMA_MINC_ENABLE;
    s_hdma_spi1_rx.Init.PeriphDataAlignment = DMA_PDATAALIGN_BYTE;
    s_hdma_spi1_rx.Init.MemDataAlignment = DMA_MDATAALIGN_BYTE;
    s_hdma_spi1_rx.Init.Mode = DMA_NORMAL;
    s_hdma_spi1_rx.Init.Priority = DMA_PRIORITY_HIGH;
    s_hdma_spi1_rx.Init.FIFOMode = DMA_FIFOMODE_DISABLE;
    if (HAL_DMA_Init(&s_hdma_spi1_rx) != HAL_OK)
    {
        return HAL_ERROR;
    }
    __HAL_LINKDMA(&s_hspi1, hdmarx, s_hdma_spi1_rx);

    /* CAN RX (priority 6) must be able to preempt the SPI batch transfer. */
    HAL_NVIC_SetPriority(SPI1_IRQn, 7U, 0U);
    HAL_NVIC_EnableIRQ(SPI1_IRQn);
    HAL_NVIC_SetPriority(DMA2_Stream3_IRQn, 7U, 0U);
    HAL_NVIC_EnableIRQ(DMA2_Stream3_IRQn);
    HAL_NVIC_SetPriority(DMA2_Stream0_IRQn, 7U, 0U);
    HAL_NVIC_EnableIRQ(DMA2_Stream0_IRQn);

    g_bsp_spi_link_stats.configured_sclk_hz = HAL_RCC_GetPCLK2Freq() / BSP_SPI_LINK_PRESCALER;
    return HAL_OK;
}

static uint8_t BSP_SPI_WaitReadyHigh(void)
{
    uint32_t start = HAL_GetTick();
    while ((uint32_t)(HAL_GetTick() - start) < BSP_SPI_READY_TIMEOUT_MS)
    {
        if (BSP_GPIO_ReadEspReady() == GPIO_PIN_SET)
        {
            /* The ESP32 asserts READY only after arming its DMA transaction.
             * A second immediate read rejects a transient edge; the previous
             * 1 ms settle delay is no longer needed. */
            __NOP();
            if (BSP_GPIO_ReadEspReady() == GPIO_PIN_SET)
            {
                ++g_bsp_spi_link_stats.spi_ready_high_count;
                g_bsp_spi_link_stats.spi_last_ready_level = 1U;
                return 1U;
            }
        }
        else
        {
            g_bsp_spi_link_stats.spi_last_ready_level = 0U;
        }
    }
    ++g_bsp_spi_link_stats.spi_ready_timeout;
    ++g_bsp_spi_link_stats.spi_timeout;
    ++g_bsp_spi_link_stats.spi_recovery_count;
    (void)HAL_SPI_Abort(&s_hspi1);
    if (HAL_SPI_DeInit(&s_hspi1) != HAL_OK || BSP_SPI_InitPeripheral() != HAL_OK)
    {
        g_bsp_spi_link_stats.state = BSP_SPI_LINK_STATE_ERROR;
        s_hardware_active = 0U;
    }
    return 0U;
}

static uint8_t BSP_SPI_WaitReadyLow(void)
{
    uint32_t start = HAL_GetTick();
    while ((uint32_t)(HAL_GetTick() - start) < BSP_SPI_READY_TIMEOUT_MS)
    {
        if (BSP_GPIO_ReadEspReady() == GPIO_PIN_RESET)
        {
            g_bsp_spi_link_stats.spi_last_ready_level = 0U;
            return 1U;
        }
        /* The 1.5 ms READY pulse can end before the next 1 ms SysTick.
         * Poll promptly after CS rises; HAL_GetTick still bounds the wait. */
    }
    ++g_bsp_spi_link_stats.spi_ready_low_timeout;
    ++g_bsp_spi_link_stats.spi_timeout;
    ++g_bsp_spi_link_stats.spi_recovery_count;
    return 0U;
}

static void BSP_SPI_Recover(void)
{
    uint32_t old_session = g_bsp_spi_link_stats.local_session_id;
    uint8_t attempt;
    uint8_t new_session_ready = 0U;

    BSP_SPI_ClearInflightAsUnacked();
    s_rx_session_initialized = 0U;
    s_peer_session_changed = 0U;
    s_rx_ack_valid = 0U;
    s_tx_ack_valid = 0U;
    g_bsp_spi_link_stats.peer_session_id = 0U;
    g_bsp_spi_link_stats.next_rx_seq = 0U;
    g_bsp_spi_link_stats.last_rx_seq = 0U;
    g_bsp_spi_link_stats.last_ack_session_id = 0U;
    g_bsp_spi_link_stats.last_ack_seq = 0U;
    g_bsp_spi_link_stats.next_tx_seq = 0U;
    BSP_GPIO_WriteStmNotify(GPIO_PIN_RESET);
    g_bsp_spi_link_stats.spi_last_notify_level = 0U;
    for (attempt = 0U; attempt < 4U; ++attempt)
    {
        if (BSP_SPI_InitSessionId() != HAL_OK)
        {
            break;
        }
        if (g_bsp_spi_link_stats.local_session_id != old_session)
        {
            new_session_ready = 1U;
            break;
        }
    }
    if (new_session_ready == 0U)
    {
        g_bsp_spi_link_stats.state = BSP_SPI_LINK_STATE_ERROR;
        s_hardware_active = 0U;
        return;
    }
    (void)HAL_SPI_Abort(&s_hspi1);
    if (HAL_SPI_DeInit(&s_hspi1) != HAL_OK || BSP_SPI_InitPeripheral() != HAL_OK)
    {
        g_bsp_spi_link_stats.state = BSP_SPI_LINK_STATE_ERROR;
        s_hardware_active = 0U;
        return;
    }
    s_hardware_active = 1U;
}

static HAL_StatusTypeDef BSP_SPI_BuildTxPlan(BSP_SPI_TxPlan_t *plan)
{
#if defined(BSP_SPI_LINK_TEST_TRANSACTIONS) && BSP_SPI_LINK_TEST_TRANSACTIONS > 0
    return BSP_SPI_BuildTestPlan(plan);
#else
    return BSP_SPI_BuildQueuedPlan(plan);
#endif
}

static void BSP_SPI_FinalizeTest(void)
{
    if (s_test_drain_sent == 0U)
    {
        return;
    }
    while (s_inflight_count != 0U)
    {
        BSP_SPI_Inflight_t *entry = &s_inflight[s_inflight_read];
        BSP_SPI_ReleaseInflightRecords(entry, 0U);
        BSP_SPI_PopInflight();
    }
    g_bsp_spi_link_stats.spi_test_done = 1U;
    if (s_test_first_us != 0U)
    {
        g_spi_test_elapsed_us = BSP_Time_GetUs() - s_test_first_us;
    }
    g_bsp_spi_link_stats.spi_test_pass =
        (uint32_t)(s_test_failed == 0U &&
                   (g_bsp_spi_link_stats.spi_test_transactions +
                    g_bsp_spi_link_stats.spi_test_drain_transactions) == BSP_SPI_LINK_TEST_TRANSACTIONS &&
                   g_bsp_spi_link_stats.spi_tx_packets == BSP_SPI_LINK_TEST_TRANSACTIONS &&
                   g_bsp_spi_link_stats.spi_test_drain_transactions == 1U &&
                   g_bsp_spi_link_stats.spi_test_records_unacked == 0U &&
                   g_bsp_spi_link_stats.spi_test_records_acked == g_bsp_spi_link_stats.spi_test_records_sent &&
                   g_bsp_spi_link_stats.spi_seq_gap == 0U &&
                   g_bsp_spi_link_stats.spi_seq_missing_total == 0U &&
                   g_bsp_spi_link_stats.spi_crc_fail == 0U &&
                   g_bsp_spi_link_stats.spi_invalid_packets == 0U &&
                   g_bsp_spi_link_stats.spi_unsupported_type == 0U &&
                   g_bsp_spi_link_stats.spi_record_fail == 0U &&
                   g_bsp_spi_link_stats.spi_duplicate == 0U &&
                   g_bsp_spi_link_stats.spi_reordered == 0U &&
                   g_bsp_spi_link_stats.spi_dispatch_drop == 0U &&
                   g_bsp_spi_link_stats.spi_timeout == 0U &&
                   g_bsp_spi_link_stats.spi_ack_rx >= 2U);
#if defined(BSP_SPI_LINK_DUPLEX_DIAGNOSTIC)
    g_bsp_spi_link_stats.spi_test_pass &=
        (uint32_t)(g_bsp_spi_link_stats.spi_test_rx_records_checked ==
                   (BSP_SPI_LINK_TEST_TRANSACTIONS - 2U) * BSP_SPI_MAX_RECORDS_PER_PACKET &&
                   g_bsp_spi_link_stats.spi_test_rx_record_mismatch == 0U);
#endif
    g_bsp_spi_link_stats.state = BSP_SPI_LINK_STATE_TEST_DONE;
    BSP_GPIO_WriteStmNotify(GPIO_PIN_RESET);
}

void BSP_SPI_Link_Service(void)
{
    HAL_StatusTypeDef status;
    uint32_t current_tx_seq;
    uint8_t data_sent = 0U;
    uint32_t t_start;
    uint32_t t_plan;
    uint32_t t_ready;
    uint32_t t_xfer;
    uint32_t t_end;

    if (s_hardware_active == 0U || g_bsp_spi_link_stats.state == BSP_SPI_LINK_STATE_ERROR ||
        g_bsp_spi_link_stats.spi_test_done != 0U)
    {
        return;
    }
    t_start = (uint32_t)BSP_Time_GetUs();

    if (s_wait_ready_low != 0U)
    {
        g_bsp_spi_link_stats.state = BSP_SPI_LINK_STATE_WAIT_READY;
        if (!BSP_SPI_WaitReadyLow())
        {
            s_test_failed = 1U;
            BSP_SPI_Recover();
            return;
        }
        s_wait_ready_low = 0U;
    }

    memset(&s_tx_plan, 0, sizeof(s_tx_plan));
    status = BSP_SPI_BuildTxPlan(&s_tx_plan);
    if (status == HAL_BUSY)
    {
        g_bsp_spi_link_stats.state = BSP_SPI_LINK_STATE_IDLE;
        BSP_GPIO_WriteStmNotify(GPIO_PIN_RESET);
        g_bsp_spi_link_stats.spi_last_notify_level = 0U;
        return;
    }
    if (status != HAL_OK)
    {
        ++g_bsp_spi_link_stats.spi_plan_build_errors;
        s_test_failed = 1U;
        g_bsp_spi_link_stats.state = BSP_SPI_LINK_STATE_ERROR;
        s_hardware_active = 0U;
        return;
    }

    BSP_GPIO_WriteStmNotify(GPIO_PIN_SET);
    g_bsp_spi_link_stats.spi_last_notify_level = 1U;
    g_bsp_spi_link_stats.state = BSP_SPI_LINK_STATE_WAIT_READY;
    t_plan = (uint32_t)BSP_Time_GetUs();
    if (!BSP_SPI_WaitReadyHigh())
    {
        s_test_failed = 1U;
        return;
    }
    t_ready = (uint32_t)BSP_Time_GetUs();

    current_tx_seq = s_tx_plan.seq;
    g_bsp_spi_link_stats.spi_last_tx_crc = BSP_SPI_ReadU32(&s_tx_plan.bytes[28]);
    BSP_GPIO_WriteSpiCs(GPIO_PIN_RESET);
    g_bsp_spi_link_stats.state = BSP_SPI_LINK_STATE_ACTIVE;
    status = HAL_SPI_TransmitReceive_DMA(&s_hspi1, s_tx_plan.bytes, s_rx_transaction,
                                         BSP_SPI_TRANSACTION_BYTES);
    if (status == HAL_OK)
    {
        uint32_t transfer_start = HAL_GetTick();
        for (;;)
        {
            HAL_SPI_StateTypeDef spi_state = HAL_SPI_GetState(&s_hspi1);
            if (spi_state == HAL_SPI_STATE_READY)
            {
                break;
            }
            if (spi_state == HAL_SPI_STATE_ERROR)
            {
                status = HAL_ERROR;
                break;
            }
            if ((uint32_t)(HAL_GetTick() - transfer_start) >= BSP_SPI_TRANSACTION_TIMEOUT_MS)
            {
                status = HAL_TIMEOUT;
                (void)HAL_SPI_Abort(&s_hspi1);
                break;
            }
        }
    }
    BSP_GPIO_WriteSpiCs(GPIO_PIN_SET);
    s_wait_ready_low = 1U;
    BSP_GPIO_WriteStmNotify(GPIO_PIN_RESET);
    g_bsp_spi_link_stats.spi_last_notify_level = 0U;
    t_xfer = (uint32_t)BSP_Time_GetUs();
    if (status != HAL_OK)
    {
        ++g_bsp_spi_link_stats.spi_timeout;
        ++g_bsp_spi_link_stats.spi_short_transaction;
        ++g_bsp_spi_link_stats.spi_recovery_count;
        s_test_failed = 1U;
        BSP_SPI_Recover();
        return;
    }
    if (!BSP_SPI_WaitReadyLow())
    {
        s_test_failed = 1U;
        BSP_SPI_Recover();
        return;
    }
    s_wait_ready_low = 0U;

    ++g_bsp_spi_link_stats.spi_tx_packets;
    ++g_bsp_spi_link_stats.next_tx_seq;
    if (s_tx_plan.is_test != 0U && s_test_first_us == 0U)
    {
        s_test_first_us = BSP_Time_GetUs();
    }
    s_last_tx_ms = HAL_GetTick();
    if (s_tx_plan.record_count != 0U)
    {
        if (!BSP_SPI_AddInflight(current_tx_seq, s_tx_plan.record_count,
                                 (BSP_SPI_InflightSource_t)s_tx_plan.source))
        {
            ++g_bsp_spi_link_stats.spi_tx_records_unacked;
            s_test_failed = 1U;
        }
        g_bsp_spi_link_stats.spi_tx_records += s_tx_plan.record_count;
        if (s_tx_plan.is_test != 0U)
        {
            g_bsp_spi_link_stats.spi_test_records_sent += s_tx_plan.record_count;
            s_test_record_serial += s_tx_plan.record_count;
        }
        data_sent = 1U;
    }
    if (s_tx_plan.is_test != 0U)
    {
        if (s_tx_plan.is_test_drain != 0U)
        {
            ++g_bsp_spi_link_stats.spi_test_drain_transactions;
            s_test_drain_sent = 1U;
        }
        else
        {
            ++g_bsp_spi_link_stats.spi_test_transactions;
        }
    }

    g_bsp_spi_link_stats.spi_last_rx_crc = BSP_SPI_ReadU32(&s_rx_transaction[28]);
    (void)BSP_SPI_ProcessRxPacket(s_rx_transaction, current_tx_seq);
    if (s_peer_session_changed != 0U)
    {
        s_peer_session_changed = 0U;
        BSP_SPI_Recover();
        return;
    }
#if defined(BSP_SPI_LINK_DUPLEX_DIAGNOSTIC)
    BSP_SPI_DrainDuplexTestRecords();
#endif
    if (data_sent == 0U && s_tx_plan.is_test_drain != 0U)
    {
        BSP_SPI_FinalizeTest();
    }

#if defined(BSP_SPI_LINK_TEST_TRANSACTIONS) && BSP_SPI_LINK_TEST_TRANSACTIONS > 0
    /* The first HELLO transaction can carry a stale PING from the peer's
     * previous session. Clear that reset-junction artifact once, after the
     * HELLO has been processed, so the pass flag covers transactions 2..N. */
    if (s_tx_plan.is_test != 0U &&
        g_bsp_spi_link_stats.spi_test_transactions == 1U &&
        g_bsp_spi_link_stats.spi_test_drain_transactions == 0U)
    {
        BSP_SPI_ResetTestWindowCounters();
    }
#endif

    t_end = (uint32_t)BSP_Time_GetUs();
    g_spi_diag_plan_us += t_plan - t_start;
    g_spi_diag_ready_wait_us += t_ready - t_plan;
    g_spi_diag_transfer_us += t_xfer - t_ready;
    g_spi_diag_post_us += t_end - t_xfer;
    ++g_spi_diag_count;
}
#endif /* BSP_SPI_LINK_ENABLE */

HAL_StatusTypeDef BSP_SPI_Link_Init(void)
{
    memset((void *)&g_bsp_spi_link_stats, 0, sizeof(g_bsp_spi_link_stats));
    memset(&s_rx_queue, 0, sizeof(s_rx_queue));
    memset(&s_tx_queue, 0, sizeof(s_tx_queue));
    s_rx_queue.record = s_rx_records;
    s_rx_queue.size = BSP_SPI_RX_RECORD_QUEUE_SIZE;
    s_tx_queue.record = s_tx_records;
    s_tx_queue.size = BSP_SPI_TX_RECORD_QUEUE_SIZE;
    BSP_SPI_InitCrcTable();
    g_spi_test_elapsed_us = 0U;
    g_spi_diag_plan_us = 0U;
    g_spi_diag_ready_wait_us = 0U;
    g_spi_diag_transfer_us = 0U;
    g_spi_diag_post_us = 0U;
    g_spi_diag_count = 0U;
#if defined(BSP_SPI_LINK_ENABLE)
    memset(s_inflight, 0, sizeof(s_inflight));
    s_inflight_read = 0U;
    s_inflight_write = 0U;
    s_inflight_count = 0U;
    s_rx_session_initialized = 0U;
    s_peer_session_changed = 0U;
    s_rx_ack_valid = 0U;
    s_tx_ack_valid = 0U;
    s_wait_ready_low = 0U;
    s_test_drain_sent = 0U;
    s_test_failed = 0U;
    s_test_first_us = 0U;
    s_rng_initialized = 0U;
    s_hardware_active = 0U;
    s_last_tx_ms = HAL_GetTick();
    s_test_record_serial = 0U;
#endif
    s_tx_reserved_records = 0U;

    g_bsp_spi_link_stats.magic = BSP_SPI_LINK_STATS_MAGIC;
    g_bsp_spi_link_stats.version = BSP_SPI_LINK_STATS_VERSION;
    g_bsp_spi_link_stats.protocol_selftest_status = BSP_SPI_SELFTEST_NOT_RUN;
    g_bsp_spi_link_stats.configured_sclk_hz = 0U;
    g_bsp_spi_link_stats.spi_test_target_transactions = BSP_SPI_LINK_TEST_TRANSACTIONS;
    if (BSP_SPI_Link_RunProtocolSelfTests() != HAL_OK)
    {
        g_bsp_spi_link_stats.protocol_selftest_status = BSP_SPI_SELFTEST_FAIL;
        return HAL_ERROR;
    }
    g_bsp_spi_link_stats.protocol_selftest_status = BSP_SPI_SELFTEST_PASS;

#if defined(BSP_SPI_LINK_ENABLE)
    if (BSP_SPI_InitSessionId() != HAL_OK || BSP_SPI_InitPeripheral() != HAL_OK)
    {
        g_bsp_spi_link_stats.state = BSP_SPI_LINK_STATE_ERROR;
        return HAL_ERROR;
    }
    BSP_GPIO_WriteSpiCs(GPIO_PIN_SET);
    BSP_GPIO_WriteStmNotify(GPIO_PIN_RESET);
    g_bsp_spi_link_stats.hardware_enabled = 1U;
    g_bsp_spi_link_stats.state = BSP_SPI_LINK_STATE_IDLE;
    s_hardware_active = 1U;
    return HAL_OK;
#else
    g_bsp_spi_link_stats.hardware_enabled = 0U;
    g_bsp_spi_link_stats.state = BSP_SPI_LINK_STATE_GATED;
    return HAL_OK;
#endif
}

#if !defined(BSP_SPI_LINK_ENABLE)
void BSP_SPI_Link_Service(void)
{
    /* The hardware gate stays off until READY polarity and board wiring are measured. */
}
#endif

uint8_t BSP_SPI_Link_IsFaulted(void)
{
    if (g_bsp_spi_link_stats.state == BSP_SPI_LINK_STATE_ERROR)
    {
        return 1U;
    }
    if (g_bsp_spi_link_stats.protocol_selftest_status != BSP_SPI_SELFTEST_PASS)
    {
        return 1U;
    }
    return 0U;
}

void BSP_SPI_IRQHandler(void)
{
#if defined(BSP_SPI_LINK_ENABLE)
    HAL_SPI_IRQHandler(&s_hspi1);
#endif
}

void BSP_SPI_DMA_TX_IRQHandler(void)
{
#if defined(BSP_SPI_LINK_ENABLE)
    HAL_DMA_IRQHandler(&s_hdma_spi1_tx);
#endif
}

void BSP_SPI_DMA_RX_IRQHandler(void)
{
#if defined(BSP_SPI_LINK_ENABLE)
    HAL_DMA_IRQHandler(&s_hdma_spi1_rx);
#endif
}
