#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SPI_PROTO_V1_VERSION 2U
#define SPI_PROTO_V1_HEADER_BYTES 32U
#define SPI_PROTO_V1_RECORD_BYTES 24U
#define SPI_PROTO_V1_MAX_TRANSACTION_BYTES 4096U
#define SPI_PROTO_V1_FLAG_ACK_VALID 0x0001U

typedef enum {
    SPI_PROTO_V1_TYPE_HELLO = 1,
    SPI_PROTO_V1_TYPE_PING = 2,
    SPI_PROTO_V1_TYPE_DATA = 3,
    SPI_PROTO_V1_TYPE_STATS = 4,
    SPI_PROTO_V1_TYPE_ERROR = 5,
} spi_proto_v1_type_t;

typedef enum {
    SPI_PROTO_V1_OK = 0,
    SPI_PROTO_V1_ERR_ARGUMENT,
    SPI_PROTO_V1_ERR_SHORT,
    SPI_PROTO_V1_ERR_MAGIC,
    SPI_PROTO_V1_ERR_VERSION,
    SPI_PROTO_V1_ERR_TYPE,
    SPI_PROTO_V1_ERR_UNSUPPORTED,
    SPI_PROTO_V1_ERR_LENGTH,
    SPI_PROTO_V1_ERR_CRC,
    SPI_PROTO_V1_ERR_PADDING,
    SPI_PROTO_V1_ERR_RECORD,
} spi_proto_v1_result_t;

typedef struct {
    uint8_t type;
    uint16_t flags;
    uint32_t session_id;
    uint32_t seq;
    uint32_t ack_session_id;
    uint32_t ack_seq;
    uint16_t payload_len;
    uint16_t record_count;
} spi_proto_v1_header_t;

typedef struct {
    uint8_t channel;
    uint8_t frame_type;
    uint8_t flags;
    uint8_t dlc;
    uint32_t can_id;
    uint64_t timestamp_us;
    uint8_t data[8];
} spi_proto_v1_record_t;

uint32_t spi_proto_v1_crc32(const uint8_t *data, size_t length);
spi_proto_v1_result_t spi_proto_v1_encode(
    uint8_t *transaction,
    size_t transaction_bytes,
    const spi_proto_v1_header_t *header,
    const uint8_t *payload);
spi_proto_v1_result_t spi_proto_v1_decode(
    const uint8_t *transaction,
    size_t transaction_bytes,
    spi_proto_v1_header_t *header);
spi_proto_v1_result_t spi_proto_v1_encode_record(
    uint8_t output[SPI_PROTO_V1_RECORD_BYTES],
    const spi_proto_v1_record_t *record);
spi_proto_v1_result_t spi_proto_v1_decode_record(
    const uint8_t input[SPI_PROTO_V1_RECORD_BYTES],
    spi_proto_v1_record_t *record);
