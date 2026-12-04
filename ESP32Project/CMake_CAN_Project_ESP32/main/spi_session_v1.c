#include "spi_session_v1.h"

#include <string.h>

static const uint8_t *packet_payload(const uint8_t *transaction)
{
    return transaction + SPI_PROTO_V1_HEADER_BYTES;
}

static uint32_t read_u32(const uint8_t *value)
{
    return (uint32_t)value[0] | ((uint32_t)value[1] << 8) |
           ((uint32_t)value[2] << 16) | ((uint32_t)value[3] << 24);
}

static uint64_t read_u64(const uint8_t *value)
{
    return (uint64_t)read_u32(value) | ((uint64_t)read_u32(value + 4) << 32);
}

/* 169 records x 24 B = 4056 B. Keep it out of the SPI task stack. */
static uint8_t s_tx_payload[SPI_SESSION_V1_L0_MAX_RECORDS * SPI_PROTO_V1_RECORD_BYTES];

void spi_session_v1_init(spi_session_v1_t *session, uint32_t local_session_id)
{
    if (session == NULL) {
        return;
    }
    memset(session, 0, sizeof(*session));
    session->local_session_id = local_session_id;
    session->time_token_counter = 1U;
    session->stats.spi_tx_session_id = session->local_session_id;
    session->stats.queue_capacity = (uint16_t)SPI_SESSION_V1_QUEUE_CAPACITY;
}

void spi_session_v1_restart_local(spi_session_v1_t *session,
                                  uint32_t local_session_id)
{
    if (session == NULL || local_session_id == 0U) {
        return;
    }
    session->local_session_id = local_session_id;
    session->next_tx_seq = 0U;
    session->last_tx_sent_seq = 0U;
    session->tx_last_sent_valid = false;
    session->hello_sent = false;
    session->stats.spi_tx_session_id = local_session_id;
}

spi_proto_v1_result_t spi_session_v1_prepare_tx(
    spi_session_v1_t *session,
    uint8_t *transaction,
    size_t transaction_bytes,
    spi_proto_v1_header_t *header_out)
{
    return spi_session_v1_prepare_tx_records(session, transaction,
                                             transaction_bytes, NULL, 0U,
                                             header_out);
}

spi_proto_v1_result_t spi_session_v1_prepare_tx_records(
    spi_session_v1_t *session,
    uint8_t *transaction,
    size_t transaction_bytes,
    const spi_proto_v1_record_t *records,
    uint16_t record_count,
    spi_proto_v1_header_t *header_out)
{
    if ((session == NULL) || (transaction == NULL) || (header_out == NULL) ||
        record_count > SPI_SESSION_V1_L0_MAX_RECORDS ||
        (record_count != 0U && records == NULL)) {
        return SPI_PROTO_V1_ERR_ARGUMENT;
    }

    uint8_t *const payload = s_tx_payload;
    for (uint16_t i = 0U; i < record_count; ++i) {
        const spi_proto_v1_result_t record_result = spi_proto_v1_encode_record(
            &payload[i * SPI_PROTO_V1_RECORD_BYTES], &records[i]);
        if (record_result != SPI_PROTO_V1_OK) {
            return record_result;
        }
    }

    const bool ping = session->hello_sent && record_count == 0U;
    uint16_t payload_len = (uint16_t)(record_count * SPI_PROTO_V1_RECORD_BYTES);
    const uint8_t *payload_ptr = record_count != 0U ? payload : NULL;
    if (ping) {
        memset(payload, 0, 16U);
        const bool pending = session->time_request_pending;
        const uint32_t token = pending ? session->time_request_token :
                               session->time_token_counter++;
        const uint64_t epoch = pending ? session->time_request_epoch : 0U;
        payload[0] = (uint8_t)(token & 0xFFU);
        payload[1] = (uint8_t)((token >> 8) & 0xFFU);
        payload[2] = (uint8_t)((token >> 16) & 0xFFU);
        payload[3] = (uint8_t)((token >> 24) & 0xFFU);
        for (unsigned i = 0U; i < 8U; ++i) {
            payload[4U + i] = (uint8_t)((epoch >> (8U * i)) & 0xFFU);
        }
        payload[12] = pending ? 1U : 2U;
        payload[13] = 0U;
        payload_len = 16U;
        payload_ptr = payload;
    }

    spi_proto_v1_header_t header = {
        .type = !session->hello_sent ? SPI_PROTO_V1_TYPE_HELLO :
                (record_count != 0U ? SPI_PROTO_V1_TYPE_DATA : SPI_PROTO_V1_TYPE_PING),
        .flags = session->ack_valid ? SPI_PROTO_V1_FLAG_ACK_VALID : 0U,
        .session_id = session->local_session_id,
        .seq = session->next_tx_seq,
        .ack_session_id = session->ack_valid ? session->ack_session_id : 0U,
        .ack_seq = session->ack_valid ? session->ack_seq : 0U,
        .payload_len = payload_len,
        .record_count = record_count,
    };
    if (!session->hello_sent && record_count != 0U) {
        return SPI_PROTO_V1_ERR_ARGUMENT;
    }
    const spi_proto_v1_result_t result = spi_proto_v1_encode(
        transaction,
        transaction_bytes,
        &header,
        payload_ptr);
    if (result == SPI_PROTO_V1_OK) {
        *header_out = header;
    }
    return result;
}

void spi_session_v1_complete_tx(
    spi_session_v1_t *session,
    const spi_proto_v1_header_t *header,
    bool exact_length)
{
    if ((session == NULL) || (header == NULL) || !exact_length) {
        return;
    }

    session->stats.spi_tx_packets++;
    session->stats.spi_tx_session_id = session->local_session_id;
    session->stats.spi_tx_last_seq = header->seq;
    session->tx_last_sent_valid = true;
    session->last_tx_sent_seq = header->seq;
    session->hello_sent = true;
    session->next_tx_seq++;
}

static bool seq_is_not_after(uint32_t candidate, uint32_t latest)
{
    return (int32_t)(candidate - latest) <= 0;
}

static bool update_remote_ack(
    spi_session_v1_t *session,
    const spi_proto_v1_header_t *header)
{
    if ((header->flags & SPI_PROTO_V1_FLAG_ACK_VALID) == 0U) {
        return true;
    }
    if ((header->ack_session_id == session->local_session_id) &&
        session->tx_last_sent_valid &&
        seq_is_not_after(header->ack_seq, session->last_tx_sent_seq)) {
        session->stats.spi_ack_received++;
        return true;
    }
    session->stats.spi_ack_invalid++;
    return false;
}

static bool accept_session_and_sequence(
    spi_session_v1_t *session,
    const spi_proto_v1_header_t *header,
    uint32_t *gap_out)
{
    *gap_out = 0U;
    if (!session->remote_session_valid ||
        (header->session_id != session->remote_session_id)) {
        if ((header->type != SPI_PROTO_V1_TYPE_HELLO) || (header->seq != 0U)) {
            session->stats.spi_session_recovery_count++;
            session->stats.spi_protocol_fail++;
            return false;
        }
        session->remote_session_id = header->session_id;
        session->remote_session_valid = true;
        session->expected_rx_seq = 0U;
        session->last_rx_valid = false;
        session->ack_valid = false;
        session->stats.spi_session_recovery_count++;
    }

    if (header->seq != session->expected_rx_seq) {
        if (session->last_rx_valid && (header->seq == session->last_rx_seq)) {
            session->stats.spi_duplicate++;
            return false;
        }
        const uint32_t missing = header->seq - session->expected_rx_seq;
        if (missing >= 0x80000000U) {
            session->stats.spi_duplicate++;
            return false;
        }
        *gap_out = missing;
    }
    return true;
}

bool spi_session_v1_process_rx(
    spi_session_v1_t *session,
    const uint8_t *transaction,
    size_t transaction_bytes)
{
    if ((session == NULL) || (transaction == NULL)) {
        return false;
    }

    spi_proto_v1_header_t header = {0};
    const spi_proto_v1_result_t result = spi_proto_v1_decode(
        transaction,
        transaction_bytes,
        &header);
    if (result != SPI_PROTO_V1_OK) {
        if (result == SPI_PROTO_V1_ERR_CRC) {
            session->stats.spi_crc_fail++;
        } else {
            session->stats.spi_protocol_fail++;
        }
        return false;
    }

    session->stats.spi_rx_packets++;
    if ((header.flags & (uint16_t)~SPI_PROTO_V1_FLAG_ACK_VALID) != 0U) {
        session->stats.spi_unknown_flags++;
    }
    (void)update_remote_ack(session, &header);

    uint32_t missing_sequences = 0U;
    if (!accept_session_and_sequence(session, &header, &missing_sequences)) {
        return false;
    }

    if (header.type == SPI_PROTO_V1_TYPE_DATA) {
        if ((header.record_count > SPI_SESSION_V1_L0_MAX_RECORDS) ||
            (header.record_count > (SPI_SESSION_V1_QUEUE_CAPACITY - session->queue_count))) {
            session->stats.dispatch_drop += header.record_count;
            return false;
        }
        const uint8_t *payload = packet_payload(transaction);
        for (uint16_t i = 0U; i < header.record_count; ++i) {
            spi_proto_v1_record_t record;
            if (spi_proto_v1_decode_record(
                    payload + ((size_t)i * SPI_PROTO_V1_RECORD_BYTES),
                    &record) != SPI_PROTO_V1_OK) {
                session->stats.spi_protocol_fail++;
                return false;
            }
            session->queue[session->queue_tail] = record;
            session->queue_tail = (uint16_t)((session->queue_tail + 1U) %
                                             SPI_SESSION_V1_QUEUE_CAPACITY);
            session->queue_count++;
        }
        session->stats.spi_records_queued += header.record_count;
        if (session->queue_count > session->stats.queue_highwater) {
            session->stats.queue_highwater = session->queue_count;
        }
    } else if (header.type == SPI_PROTO_V1_TYPE_PING && header.payload_len == 16U) {
        const uint8_t *payload = packet_payload(transaction);
        session->time_status_token = read_u32(payload);
        session->time_status_epoch = read_u64(payload + 4);
        session->time_last_action = payload[12];
        session->time_status_code = payload[13];
        session->time_status_valid =
            session->time_status_code == 0U && session->time_status_epoch > 1700000000ULL;
        if (session->time_request_pending &&
            session->time_last_action == 1U &&
            session->time_status_token == session->time_request_token &&
            session->time_status_code == 0U) {
            session->time_request_pending = false;
            session->time_sync_count++;
        }
    }

    if (missing_sequences != 0U) {
        session->stats.spi_seq_gap_events++;
        session->stats.spi_seq_missing += missing_sequences;
    }

    session->last_rx_seq = header.seq;
    session->last_rx_valid = true;
    session->expected_rx_seq = header.seq + 1U;
    session->ack_session_id = header.session_id;
    session->ack_seq = header.seq;
    session->ack_valid = true;
    session->stats.spi_rx_session_id = header.session_id;
    session->stats.spi_rx_last_seq = header.seq;
    session->stats.spi_ack_session_id = session->ack_session_id;
    session->stats.spi_ack_seq = session->ack_seq;
    session->stats.queue_count = session->queue_count;
    return true;
}

bool spi_session_v1_pop_record(
    spi_session_v1_t *session,
    spi_proto_v1_record_t *record)
{
    if ((session == NULL) || (record == NULL) || (session->queue_count == 0U)) {
        return false;
    }
    *record = session->queue[session->queue_head];
    session->queue_head = (uint16_t)((session->queue_head + 1U) %
                                     SPI_SESSION_V1_QUEUE_CAPACITY);
    session->queue_count--;
    session->stats.queue_count = session->queue_count;
    session->stats.spi_records_popped++;
    return true;
}

void spi_session_v1_snapshot(
    const spi_session_v1_t *session,
    spi_session_v1_stats_t *stats)
{
    if ((session != NULL) && (stats != NULL)) {
        *stats = session->stats;
        stats->queue_count = session->queue_count;
    }
}

void spi_session_v1_request_time_set(spi_session_v1_t *session, uint64_t utc_epoch)
{
    if (session == NULL || utc_epoch < 1700000000ULL) {
        return;
    }
    session->time_request_pending = true;
    session->time_request_epoch = utc_epoch;
    session->time_request_token = session->time_token_counter++;
}

bool spi_session_v1_get_time_status(
    const spi_session_v1_t *session,
    uint64_t *utc_epoch,
    bool *valid,
    uint8_t *status_code)
{
    if (session == NULL) {
        return false;
    }
    if (utc_epoch != NULL) {
        *utc_epoch = session->time_status_epoch;
    }
    if (valid != NULL) {
        *valid = session->time_status_valid;
    }
    if (status_code != NULL) {
        *status_code = session->time_status_code;
    }
    return session->time_status_valid;
}
