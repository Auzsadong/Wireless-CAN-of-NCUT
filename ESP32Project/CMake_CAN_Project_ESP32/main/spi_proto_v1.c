#include "spi_proto_v1.h"

#include <string.h>

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t read_le64(const uint8_t *p)
{
    return (uint64_t)read_le32(p) | ((uint64_t)read_le32(p + 4) << 32);
}

static void write_le16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static void write_le32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static void write_le64(uint8_t *p, uint64_t value)
{
    write_le32(p, (uint32_t)value);
    write_le32(p + 4, (uint32_t)(value >> 32));
}

static uint32_t s_crc_table[256];
static bool s_crc_table_ready;

static void crc32_init_table(void)
{
    for (uint32_t i = 0U; i < 256U; ++i) {
        uint32_t value = i;
        for (uint32_t bit = 0U; bit < 8U; ++bit) {
            value = ((value & 1U) != 0U) ? ((value >> 1) ^ 0xEDB88320U)
                                         : (value >> 1);
        }
        s_crc_table[i] = value;
    }
    s_crc_table_ready = true;
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t length)
{
    if (!s_crc_table_ready) {
        crc32_init_table();
    }
    for (size_t i = 0; i < length; ++i) {
        crc = s_crc_table[(crc ^ data[i]) & 0xFFU] ^ (crc >> 8);
    }
    return crc;
}

uint32_t spi_proto_v1_crc32(const uint8_t *data, size_t length)
{
    if ((data == NULL) && (length != 0U)) {
        return 0U;
    }
    return crc32_update(0xFFFFFFFFU, data, length) ^ 0xFFFFFFFFU;
}

static uint32_t packet_crc32(const uint8_t *transaction, uint16_t payload_len)
{
    uint32_t crc = crc32_update(0xFFFFFFFFU, transaction, 28U);
    crc = crc32_update(crc, transaction + SPI_PROTO_V1_HEADER_BYTES, payload_len);
    return crc ^ 0xFFFFFFFFU;
}

static bool valid_transaction_size(size_t transaction_bytes)
{
    return (transaction_bytes >= SPI_PROTO_V1_HEADER_BYTES) &&
           (transaction_bytes <= SPI_PROTO_V1_MAX_TRANSACTION_BYTES) &&
           ((transaction_bytes & 3U) == 0U);
}

static bool valid_record(const spi_proto_v1_record_t *record)
{
    if ((record == NULL) ||
        ((record->channel != 1U) && (record->channel != 2U)) ||
        (record->frame_type > 1U) ||
        ((record->flags & (uint8_t)~0x07U) != 0U) ||
        (record->dlc > 8U)) {
        return false;
    }

    const uint32_t max_id = record->frame_type == 0U ? 0x7FFU : 0x1FFFFFFFU;
    if (record->can_id > max_id) {
        return false;
    }

    const bool remote = (record->flags & 1U) != 0U;
    for (uint8_t i = 0U; i < 8U; ++i) {
        if ((remote || (i >= record->dlc)) && (record->data[i] != 0U)) {
            return false;
        }
    }
    return true;
}

spi_proto_v1_result_t spi_proto_v1_encode_record(
    uint8_t output[SPI_PROTO_V1_RECORD_BYTES],
    const spi_proto_v1_record_t *record)
{
    if ((output == NULL) || (record == NULL)) {
        return SPI_PROTO_V1_ERR_ARGUMENT;
    }
    if (!valid_record(record)) {
        return SPI_PROTO_V1_ERR_RECORD;
    }

    output[0] = record->channel;
    output[1] = record->frame_type;
    output[2] = record->flags;
    output[3] = record->dlc;
    write_le32(output + 4, record->can_id);
    write_le64(output + 8, record->timestamp_us);
    memcpy(output + 16, record->data, sizeof(record->data));
    return SPI_PROTO_V1_OK;
}

spi_proto_v1_result_t spi_proto_v1_decode_record(
    const uint8_t input[SPI_PROTO_V1_RECORD_BYTES],
    spi_proto_v1_record_t *record)
{
    if ((input == NULL) || (record == NULL)) {
        return SPI_PROTO_V1_ERR_ARGUMENT;
    }

    record->channel = input[0];
    record->frame_type = input[1];
    record->flags = input[2];
    record->dlc = input[3];
    record->can_id = read_le32(input + 4);
    record->timestamp_us = read_le64(input + 8);
    memcpy(record->data, input + 16, sizeof(record->data));
    return valid_record(record) ? SPI_PROTO_V1_OK : SPI_PROTO_V1_ERR_RECORD;
}

static spi_proto_v1_result_t validate_payload(
    const spi_proto_v1_header_t *header,
    const uint8_t *payload,
    size_t transaction_bytes)
{
    if ((header->type < SPI_PROTO_V1_TYPE_HELLO) ||
        (header->type > SPI_PROTO_V1_TYPE_ERROR)) {
        return SPI_PROTO_V1_ERR_TYPE;
    }
    if ((header->type == SPI_PROTO_V1_TYPE_STATS) ||
        (header->type == SPI_PROTO_V1_TYPE_ERROR)) {
        return SPI_PROTO_V1_ERR_UNSUPPORTED;
    }
    if (header->session_id == 0U) {
        return SPI_PROTO_V1_ERR_LENGTH;
    }
    if (header->payload_len > (transaction_bytes - SPI_PROTO_V1_HEADER_BYTES)) {
        return SPI_PROTO_V1_ERR_LENGTH;
    }
    if (header->type == SPI_PROTO_V1_TYPE_HELLO) {
        return ((header->payload_len == 0U) && (header->record_count == 0U))
                   ? SPI_PROTO_V1_OK
                   : SPI_PROTO_V1_ERR_LENGTH;
    }
    if (header->type == SPI_PROTO_V1_TYPE_PING) {
        return (((header->payload_len == 0U) || (header->payload_len == 16U)) &&
                (header->record_count == 0U))
                   ? SPI_PROTO_V1_OK
                   : SPI_PROTO_V1_ERR_LENGTH;
    }

    if ((header->payload_len != ((size_t)header->record_count * SPI_PROTO_V1_RECORD_BYTES)) ||
        (header->record_count > ((transaction_bytes - SPI_PROTO_V1_HEADER_BYTES) /
                                 SPI_PROTO_V1_RECORD_BYTES))) {
        return SPI_PROTO_V1_ERR_LENGTH;
    }

    for (uint16_t i = 0U; i < header->record_count; ++i) {
        spi_proto_v1_record_t record;
        const spi_proto_v1_result_t result = spi_proto_v1_decode_record(
            payload + ((size_t)i * SPI_PROTO_V1_RECORD_BYTES),
            &record);
        if (result != SPI_PROTO_V1_OK) {
            return result;
        }
    }
    return SPI_PROTO_V1_OK;
}

spi_proto_v1_result_t spi_proto_v1_encode(
    uint8_t *transaction,
    size_t transaction_bytes,
    const spi_proto_v1_header_t *header,
    const uint8_t *payload)
{
    if ((transaction == NULL) || (header == NULL) ||
        !valid_transaction_size(transaction_bytes) ||
        ((header->payload_len != 0U) && (payload == NULL))) {
        return SPI_PROTO_V1_ERR_ARGUMENT;
    }
    if ((header->flags & (uint16_t)~SPI_PROTO_V1_FLAG_ACK_VALID) != 0U) {
        return SPI_PROTO_V1_ERR_ARGUMENT;
    }

    const spi_proto_v1_result_t payload_result = validate_payload(
        header,
        payload,
        transaction_bytes);
    if (payload_result != SPI_PROTO_V1_OK) {
        return payload_result;
    }

    memset(transaction, 0, transaction_bytes);
    transaction[0] = 'W';
    transaction[1] = 'C';
    transaction[2] = 'A';
    transaction[3] = 'N';
    transaction[4] = SPI_PROTO_V1_VERSION;
    transaction[5] = header->type;
    write_le16(transaction + 6, header->flags);
    write_le32(transaction + 8, header->session_id);
    write_le32(transaction + 12, header->seq);
    write_le32(transaction + 16, header->ack_session_id);
    write_le32(transaction + 20, header->ack_seq);
    write_le16(transaction + 24, header->payload_len);
    write_le16(transaction + 26, header->record_count);
    if (header->payload_len != 0U) {
        memcpy(transaction + SPI_PROTO_V1_HEADER_BYTES, payload, header->payload_len);
    }
    write_le32(transaction + 28, packet_crc32(transaction, header->payload_len));
    return SPI_PROTO_V1_OK;
}

spi_proto_v1_result_t spi_proto_v1_decode(
    const uint8_t *transaction,
    size_t transaction_bytes,
    spi_proto_v1_header_t *header)
{
    if ((transaction == NULL) || (header == NULL)) {
        return SPI_PROTO_V1_ERR_ARGUMENT;
    }
    if (!valid_transaction_size(transaction_bytes)) {
        return SPI_PROTO_V1_ERR_SHORT;
    }
    if ((transaction[0] != 'W') || (transaction[1] != 'C') ||
        (transaction[2] != 'A') || (transaction[3] != 'N')) {
        return SPI_PROTO_V1_ERR_MAGIC;
    }
    if (transaction[4] != SPI_PROTO_V1_VERSION) {
        return SPI_PROTO_V1_ERR_VERSION;
    }

    header->type = transaction[5];
    header->flags = read_le16(transaction + 6);
    header->session_id = read_le32(transaction + 8);
    header->seq = read_le32(transaction + 12);
    header->ack_session_id = read_le32(transaction + 16);
    header->ack_seq = read_le32(transaction + 20);
    header->payload_len = read_le16(transaction + 24);
    header->record_count = read_le16(transaction + 26);

    if ((header->type < SPI_PROTO_V1_TYPE_HELLO) ||
        (header->type > SPI_PROTO_V1_TYPE_ERROR)) {
        return SPI_PROTO_V1_ERR_TYPE;
    }
    if ((header->type == SPI_PROTO_V1_TYPE_STATS) ||
        (header->type == SPI_PROTO_V1_TYPE_ERROR)) {
        return SPI_PROTO_V1_ERR_UNSUPPORTED;
    }
    if (header->payload_len > (transaction_bytes - SPI_PROTO_V1_HEADER_BYTES)) {
        return SPI_PROTO_V1_ERR_LENGTH;
    }
    const uint32_t received_crc = read_le32(transaction + 28);
    if (received_crc != packet_crc32(transaction, header->payload_len)) {
        return SPI_PROTO_V1_ERR_CRC;
    }

    const uint8_t *payload = transaction + SPI_PROTO_V1_HEADER_BYTES;
    const spi_proto_v1_result_t payload_result = validate_payload(
        header,
        payload,
        transaction_bytes);
    if (payload_result != SPI_PROTO_V1_OK) {
        return payload_result;
    }

    const size_t padding_offset = SPI_PROTO_V1_HEADER_BYTES + header->payload_len;
    for (size_t i = padding_offset; i < transaction_bytes; ++i) {
        if (transaction[i] != 0U) {
            return SPI_PROTO_V1_ERR_PADDING;
        }
    }
    return SPI_PROTO_V1_OK;
}
