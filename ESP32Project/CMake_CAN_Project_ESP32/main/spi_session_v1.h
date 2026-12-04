#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "spi_proto_v1.h"

#define SPI_SESSION_V1_L0_TRANSACTION_BYTES 4096U
#define SPI_SESSION_V1_QUEUE_CAPACITY 4096U
#define SPI_SESSION_V1_L0_MAX_RECORDS 169U

typedef struct {
    uint32_t spi_rx_packets;
    uint32_t spi_tx_packets;
    uint32_t spi_crc_fail;
    uint32_t spi_protocol_fail;
    uint32_t spi_seq_gap_events;
    uint32_t spi_seq_missing;
    uint32_t spi_duplicate;
    uint32_t spi_unknown_flags;
    uint32_t spi_ack_received;
    uint32_t spi_ack_invalid;
    uint32_t spi_session_recovery_count;
    uint32_t spi_records_queued;
    uint32_t spi_records_popped;
    uint32_t dispatch_drop;
    uint32_t queue_highwater;
    uint32_t spi_rx_session_id;
    uint32_t spi_rx_last_seq;
    uint32_t spi_tx_session_id;
    uint32_t spi_tx_last_seq;
    uint32_t spi_ack_session_id;
    uint32_t spi_ack_seq;
    uint16_t queue_count;
    uint16_t queue_capacity;
} spi_session_v1_stats_t;

typedef struct {
    uint32_t local_session_id;
    uint32_t next_tx_seq;
    uint32_t remote_session_id;
    uint32_t expected_rx_seq;
    uint32_t last_rx_seq;
    uint32_t ack_session_id;
    uint32_t ack_seq;
    uint32_t last_tx_sent_seq;
    bool remote_session_valid;
    bool last_rx_valid;
    bool ack_valid;
    bool tx_last_sent_valid;
    bool hello_sent;
    bool time_request_pending;
    bool time_status_valid;
    uint64_t time_request_epoch;
    uint64_t time_status_epoch;
    uint32_t time_request_token;
    uint32_t time_token_counter;
    uint32_t time_status_token;
    uint32_t time_sync_count;
    uint8_t time_status_code;
    uint8_t time_last_action;
    uint16_t queue_head;
    uint16_t queue_tail;
    uint16_t queue_count;
    spi_proto_v1_record_t queue[SPI_SESSION_V1_QUEUE_CAPACITY];
    spi_session_v1_stats_t stats;
} spi_session_v1_t;

void spi_session_v1_init(spi_session_v1_t *session, uint32_t local_session_id);
void spi_session_v1_restart_local(spi_session_v1_t *session,
                                  uint32_t local_session_id);
spi_proto_v1_result_t spi_session_v1_prepare_tx(
    spi_session_v1_t *session,
    uint8_t *transaction,
    size_t transaction_bytes,
    spi_proto_v1_header_t *header_out);
spi_proto_v1_result_t spi_session_v1_prepare_tx_records(
    spi_session_v1_t *session,
    uint8_t *transaction,
    size_t transaction_bytes,
    const spi_proto_v1_record_t *records,
    uint16_t record_count,
    spi_proto_v1_header_t *header_out);
void spi_session_v1_complete_tx(
    spi_session_v1_t *session,
    const spi_proto_v1_header_t *header,
    bool exact_length);
bool spi_session_v1_process_rx(
    spi_session_v1_t *session,
    const uint8_t *transaction,
    size_t transaction_bytes);
bool spi_session_v1_pop_record(
    spi_session_v1_t *session,
    spi_proto_v1_record_t *record);
void spi_session_v1_snapshot(
    const spi_session_v1_t *session,
    spi_session_v1_stats_t *stats);
void spi_session_v1_request_time_set(spi_session_v1_t *session, uint64_t utc_epoch);
bool spi_session_v1_get_time_status(
    const spi_session_v1_t *session,
    uint64_t *utc_epoch,
    bool *valid,
    uint8_t *status_code);
