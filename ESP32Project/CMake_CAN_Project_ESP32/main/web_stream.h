#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "esp_http_server.h"

typedef struct {
    uint32_t pushed;
    uint32_t sent;
    uint32_t dropped;
    uint32_t batches;
    uint32_t errors;
} web_stream_stats_t;

/* Binary stream: 8-byte batch header + N x 24-byte CanRecordV1. */
esp_err_t web_stream_start(httpd_handle_t server);
void web_stream_on_client(int fd);
void web_stream_ensure_client(int fd);
void web_stream_on_disconnect(int fd);
void web_stream_push(const uint8_t record[24]);
void web_stream_get_stats(web_stream_stats_t *stats);
