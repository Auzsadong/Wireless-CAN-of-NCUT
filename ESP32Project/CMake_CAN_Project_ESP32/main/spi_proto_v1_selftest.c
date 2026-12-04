#include "spi_proto_v1_selftest.h"

#include <string.h>

#include "esp_log.h"

#include "spi_proto_v1.h"
#include "spi_session_v1.h"

static const char *TAG = "spi_v1_test";
static spi_session_v1_t s_test_session;

static bool record_equal(
    const spi_proto_v1_record_t *left,
    const spi_proto_v1_record_t *right)
{
    return left->channel == right->channel &&
           left->frame_type == right->frame_type &&
           left->flags == right->flags &&
           left->dlc == right->dlc &&
           left->can_id == right->can_id &&
           left->timestamp_us == right->timestamp_us &&
           memcmp(left->data, right->data, sizeof(left->data)) == 0;
}

static void make_test_record(uint8_t index, spi_proto_v1_record_t *record)
{
    memset(record, 0, sizeof(*record));
    record->channel = (uint8_t)((index % 2U) + 1U);
    record->frame_type = (uint8_t)(index % 2U);
    record->flags = index == 8U ? 1U : 0U;
    record->dlc = index == 0U ? 0U : (index == 1U ? 8U : (uint8_t)index);
    record->can_id = record->frame_type != 0U
                         ? 0x18FF50E5U + index
                         : 0x400U + index;
    record->timestamp_us = 0x0102030405060708ULL + index;
    if ((record->flags & 1U) == 0U) {
        for (uint8_t byte = 0U; byte < record->dlc; ++byte) {
            record->data[byte] = (uint8_t)(index * 16U + byte + 1U);
        }
    }
}

static esp_err_t test_crc_and_hello_vector(void)
{
    static const uint8_t crc_input[] = "123456789";
    static const uint8_t expected_header[SPI_PROTO_V1_HEADER_BYTES] = {
        0x57, 0x43, 0x41, 0x4E, 0x02, 0x01, 0x00, 0x00,
        0x04, 0x03, 0x02, 0x01, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x4B, 0xDA, 0xD5, 0x11,
    };
    uint8_t transaction[SPI_SESSION_V1_L0_TRANSACTION_BYTES];
    const spi_proto_v1_header_t hello = {
        .type = SPI_PROTO_V1_TYPE_HELLO,
        .flags = 0U,
        .session_id = 0x01020304U,
        .seq = 0U,
        .ack_session_id = 0U,
        .ack_seq = 0U,
        .payload_len = 0U,
        .record_count = 0U,
    };

    if (spi_proto_v1_crc32(crc_input, sizeof(crc_input) - 1U) != 0xCBF43926U) {
        return ESP_FAIL;
    }
    if (spi_proto_v1_encode(transaction, sizeof(transaction), &hello, NULL) !=
        SPI_PROTO_V1_OK) {
        return ESP_FAIL;
    }
    if (memcmp(transaction, expected_header, sizeof(expected_header)) != 0) {
        return ESP_FAIL;
    }
    for (size_t i = SPI_PROTO_V1_HEADER_BYTES; i < sizeof(transaction); ++i) {
        if (transaction[i] != 0U) {
            return ESP_FAIL;
        }
    }
    spi_proto_v1_header_t decoded = {0};
    if (spi_proto_v1_decode(transaction, sizeof(transaction), &decoded) !=
        SPI_PROTO_V1_OK ||
        decoded.type != hello.type || decoded.session_id != hello.session_id ||
        decoded.seq != hello.seq) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t test_one_and_nine_records(void)
{
    uint8_t payload[9U * SPI_PROTO_V1_RECORD_BYTES];
    uint8_t transaction[SPI_SESSION_V1_L0_TRANSACTION_BYTES];
    for (uint16_t count = 1U; count <= 9U; count = count == 1U ? 9U : 10U) {
        for (uint16_t i = 0U; i < count; ++i) {
            spi_proto_v1_record_t source;
            make_test_record((uint8_t)i, &source);
            if (spi_proto_v1_encode_record(
                    payload + ((size_t)i * SPI_PROTO_V1_RECORD_BYTES),
                    &source) != SPI_PROTO_V1_OK) {
                return ESP_FAIL;
            }
        }

        const spi_proto_v1_header_t data_header = {
            .type = SPI_PROTO_V1_TYPE_DATA,
            .flags = 0U,
            .session_id = 0x11223344U,
            .seq = count,
            .ack_session_id = 0U,
            .ack_seq = 0U,
            .payload_len = (uint16_t)(count * SPI_PROTO_V1_RECORD_BYTES),
            .record_count = count,
        };
        if (spi_proto_v1_encode(
                transaction,
                sizeof(transaction),
                &data_header,
                payload) != SPI_PROTO_V1_OK) {
            return ESP_FAIL;
        }
        spi_proto_v1_header_t decoded_header = {0};
        if (spi_proto_v1_decode(transaction, sizeof(transaction), &decoded_header) !=
                SPI_PROTO_V1_OK ||
            decoded_header.record_count != count ||
            decoded_header.payload_len != data_header.payload_len) {
            return ESP_FAIL;
        }
        for (uint16_t i = 0U; i < count; ++i) {
            spi_proto_v1_record_t expected;
            spi_proto_v1_record_t actual;
            make_test_record((uint8_t)i, &expected);
            if (spi_proto_v1_decode_record(
                    transaction + SPI_PROTO_V1_HEADER_BYTES +
                        ((size_t)i * SPI_PROTO_V1_RECORD_BYTES),
                    &actual) != SPI_PROTO_V1_OK ||
                !record_equal(&expected, &actual)) {
                return ESP_FAIL;
            }
        }
    }
    return ESP_OK;
}

static esp_err_t test_session_ack_and_recovery_counters(void)
{
    uint8_t transaction[SPI_SESSION_V1_L0_TRANSACTION_BYTES];
    uint8_t payload[SPI_PROTO_V1_RECORD_BYTES];
    spi_proto_v1_header_t header = {0};

    spi_session_v1_init(&s_test_session, 0x55667788U);
    if (spi_session_v1_prepare_tx(
            &s_test_session,
            transaction,
            sizeof(transaction),
            &header) != SPI_PROTO_V1_OK ||
        header.type != SPI_PROTO_V1_TYPE_HELLO || header.seq != 0U) {
        return ESP_FAIL;
    }
    spi_session_v1_complete_tx(&s_test_session, &header, true);

    spi_proto_v1_header_t incoming = {
        .type = SPI_PROTO_V1_TYPE_HELLO,
        .flags = 0U,
        .session_id = 0x10203040U,
        .seq = 0U,
        .ack_session_id = 0U,
        .ack_seq = 0U,
        .payload_len = 0U,
        .record_count = 0U,
    };
    if (spi_proto_v1_encode(transaction, sizeof(transaction), &incoming, NULL) !=
            SPI_PROTO_V1_OK ||
        !spi_session_v1_process_rx(&s_test_session, transaction, sizeof(transaction))) {
        return ESP_FAIL;
    }

    incoming.type = SPI_PROTO_V1_TYPE_PING;
    incoming.flags = SPI_PROTO_V1_FLAG_ACK_VALID;
    incoming.seq = 1U;
    incoming.ack_session_id = 0x55667788U;
    incoming.ack_seq = 0U;
    if (spi_proto_v1_encode(transaction, sizeof(transaction), &incoming, NULL) !=
            SPI_PROTO_V1_OK ||
        !spi_session_v1_process_rx(&s_test_session, transaction, sizeof(transaction))) {
        return ESP_FAIL;
    }

    spi_proto_v1_record_t record;
    make_test_record(0U, &record);
    if (spi_proto_v1_encode_record(payload, &record) != SPI_PROTO_V1_OK) {
        return ESP_FAIL;
    }
    incoming.type = SPI_PROTO_V1_TYPE_DATA;
    incoming.flags = 0U;
    incoming.seq = 2U;
    incoming.ack_session_id = 0U;
    incoming.ack_seq = 0U;
    incoming.payload_len = SPI_PROTO_V1_RECORD_BYTES;
    incoming.record_count = 1U;
    if (spi_proto_v1_encode(transaction, sizeof(transaction), &incoming, payload) !=
            SPI_PROTO_V1_OK ||
        !spi_session_v1_process_rx(&s_test_session, transaction, sizeof(transaction))) {
        return ESP_FAIL;
    }
    spi_proto_v1_record_t popped;
    if (!spi_session_v1_pop_record(&s_test_session, &popped) ||
        !record_equal(&record, &popped)) {
        return ESP_FAIL;
    }

    incoming.type = SPI_PROTO_V1_TYPE_PING;
    incoming.seq = 3U;
    incoming.payload_len = 0U;
    incoming.record_count = 0U;
    if (spi_proto_v1_encode(transaction, sizeof(transaction), &incoming, NULL) !=
        SPI_PROTO_V1_OK) {
        return ESP_FAIL;
    }
    transaction[28] ^= 0x01U;
    if (spi_session_v1_process_rx(&s_test_session, transaction, sizeof(transaction))) {
        return ESP_FAIL;
    }

    incoming.seq = 4U;
    if (spi_proto_v1_encode(transaction, sizeof(transaction), &incoming, NULL) !=
            SPI_PROTO_V1_OK ||
        !spi_session_v1_process_rx(&s_test_session, transaction, sizeof(transaction))) {
        return ESP_FAIL;
    }

    spi_session_v1_stats_t stats = {0};
    spi_session_v1_snapshot(&s_test_session, &stats);
    if (stats.spi_ack_received != 1U || stats.spi_crc_fail != 1U ||
        stats.spi_seq_gap_events != 1U || stats.spi_seq_missing != 1U ||
        stats.spi_records_queued != 1U || stats.spi_records_popped != 1U ||
        stats.spi_session_recovery_count != 1U || stats.spi_ack_seq != 4U) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t spi_proto_v1_selftest(void)
{
    if (test_crc_and_hello_vector() != ESP_OK ||
        test_one_and_nine_records() != ESP_OK ||
        test_session_ack_and_recovery_counters() != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: CRC/vector, 1/9-record codec, or session checks");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG,
             "PASS: CRC-32 vector, 256-byte HELLO vector, 1/9-record codec, ACK/CRC/gap session counters");
    return ESP_OK;
}
