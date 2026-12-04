#include "web_stream.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/portmacro.h"
#include "lwip/sockets.h"

#define WEB_MAX_CLIENTS 4U
#define WEB_CLIENT_RING_BYTES (256U * 1024U)
#define WEB_RECORD_BYTES 24U
#define WEB_MAX_RECORDS_PER_FRAME 170U
#define WEB_BATCH_BYTES (8U + WEB_MAX_RECORDS_PER_FRAME * WEB_RECORD_BYTES)
#define WEB_STATS_INTERVAL_US 1000000

static const char *TAG = "web_stream";

typedef struct {
    uint8_t *ring;
    volatile int fd;
    volatile bool active;
    volatile bool send_info;
    volatile int64_t connected_us;
    volatile uint32_t head;
    volatile uint32_t tail;
    uint16_t seq;
    int64_t last_stats_us;
} web_client_t;

static web_client_t s_clients[WEB_MAX_CLIENTS];
static volatile uint8_t s_active_clients;
static TaskHandle_t s_task;
static httpd_handle_t s_server;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static web_stream_stats_t s_stats;

static uint8_t s_batch[WEB_BATCH_BYTES] __attribute__((aligned(4)));

static bool send_all(int fd, const uint8_t *data, size_t len)
{
    size_t offset = 0U;
    const int64_t deadline_us = esp_timer_get_time() + 500000;
    while (offset < len) {
        const ssize_t sent = send(fd, data + offset, len - offset, 0);
        if (sent > 0) {
            offset += (size_t)sent;
        } else if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (esp_timer_get_time() > deadline_us) {
                return false;
            }
            vTaskDelay(1);
        } else {
            return false;
        }
    }
    return true;
}

/* Send a WebSocket frame directly on the accepted socket. The IDF async
 * sender can wedge after a client disappears; this path is bounded. */
static esp_err_t send_frame(int fd, httpd_ws_type_t type, const uint8_t *payload, size_t len)
{
    uint8_t header[10];
    size_t header_len = 2U;
    const uint8_t opcode = (type == HTTPD_WS_TYPE_TEXT) ? 0x1U : 0x2U;
    header[0] = (uint8_t)(0x80U | opcode);
    if (len < 126U) {
        header[1] = (uint8_t)len;
    } else if (len < 65536U) {
        header[1] = 126U;
        header[2] = (uint8_t)(len >> 8);
        header[3] = (uint8_t)len;
        header_len = 4U;
    } else {
        header[1] = 127U;
        for (int i = 0; i < 8; ++i) {
            header[2 + i] = (uint8_t)((uint64_t)len >> (56 - 8 * i));
        }
        header_len = 10U;
    }

    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }

    if (!send_all(fd, header, header_len)) {
        return ESP_FAIL;
    }
    if (len != 0U && !send_all(fd, payload, len)) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

static bool send_info(int fd)
{
    const esp_app_desc_t *app = esp_app_get_description();
    char json[256];
    const int len = snprintf(
        json, sizeof(json),
        "{\"type\":\"info\",\"version\":1,\"record_size\":24,"
        "\"channels\":2,\"batch_max\":170,"
        "\"fw\":\"%s\",\"idf\":\"%s\"}",
        app != NULL ? app->version : "?",
        esp_get_idf_version());
    if (len > 0 && (size_t)len < sizeof(json)) {
        const esp_err_t err =
            send_frame(fd, HTTPD_WS_TYPE_TEXT, (const uint8_t *)json, (size_t)len);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "INFO send failed fd=%d: %s", fd, esp_err_to_name(err));
            return false;
        }
    }
    return true;
}

static bool send_stats(int fd)
{
    web_stream_stats_t stats;
    web_stream_get_stats(&stats);
    char json[256];
    const int len = snprintf(
        json, sizeof(json),
        "{\"type\":\"stats\",\"uptime_ms\":%" PRIu32 ","
        "\"pushed\":%" PRIu32 ",\"sent\":%" PRIu32 ",\"dropped\":%" PRIu32 ","
        "\"batches\":%" PRIu32 ",\"errors\":%" PRIu32 "}",
        (uint32_t)(esp_timer_get_time() / 1000),
        stats.pushed, stats.sent, stats.dropped,
        stats.batches, stats.errors);
    if (len > 0 && (size_t)len < sizeof(json)) {
        const esp_err_t err =
            send_frame(fd, HTTPD_WS_TYPE_TEXT, (const uint8_t *)json, (size_t)len);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "stats send failed fd=%d: %s", fd, esp_err_to_name(err));
            return false;
        }
    }
    return true;
}

static void client_deactivate(uint8_t index)
{
    if (index >= WEB_MAX_CLIENTS) {
        return;
    }
    int fd = -1;
    portENTER_CRITICAL(&s_mux);
    web_client_t *client = &s_clients[index];
    if (client->active) {
        fd = client->fd;
        client->active = false;
        client->fd = -1;
        client->send_info = false;
        if (s_active_clients > 0U) {
            --s_active_clients;
        }
        ESP_LOGI(TAG, "browser removed (fd=%d, %u left)",
                 fd, (unsigned)s_active_clients);
    }
    portEXIT_CRITICAL(&s_mux);
    if (fd >= 0) {
        /* A client must not remain visibly "connected" after the stream task
         * has abandoned it. Force a TCP close so the browser/PC reconnects. */
        (void)shutdown(fd, SHUT_RDWR);
    }
}

static void web_stream_task(void *arg)
{
    (void)arg;
    int64_t last_yield_us = 0;

    for (;;) {
        bool did_work = false;
        for (uint8_t i = 0U; i < WEB_MAX_CLIENTS; ++i) {
            web_client_t *client = &s_clients[i];
            int fd;
            bool info;
            uint32_t bytes = 0U;

            portENTER_CRITICAL(&s_mux);
            if (!client->active || client->fd < 0) {
                portEXIT_CRITICAL(&s_mux);
                continue;
            }
            fd = client->fd;
            if (client->connected_us != 0 &&
                esp_timer_get_time() - client->connected_us < 100000) {
                portEXIT_CRITICAL(&s_mux);
                continue;
            }
            info = client->send_info;
            if (info) {
                client->send_info = false;
            } else {
                const uint32_t available = client->head - client->tail;
                if (available >= WEB_RECORD_BYTES) {
                    bytes = available > (WEB_MAX_RECORDS_PER_FRAME * WEB_RECORD_BYTES)
                                ? (WEB_MAX_RECORDS_PER_FRAME * WEB_RECORD_BYTES)
                                : available;
                    bytes -= bytes % WEB_RECORD_BYTES;
                    for (uint32_t offset = 0U; offset < bytes; offset += WEB_RECORD_BYTES) {
                        memcpy(&s_batch[8U + offset],
                               &client->ring[(client->tail + offset) &
                                             (WEB_CLIENT_RING_BYTES - 1U)],
                               WEB_RECORD_BYTES);
                    }
                    client->tail += bytes;
                }
            }
            portEXIT_CRITICAL(&s_mux);

            if (s_server == NULL ||
                httpd_ws_get_fd_info(s_server, fd) != HTTPD_WS_CLIENT_WEBSOCKET) {
                /* The fd may have been closed and reused by an HTTP request.
                 * Never write a WS binary frame into an HTTP response. */
                client_deactivate(i);
                continue;
            }

            if (info && !send_info(fd)) {
                client_deactivate(i);
                continue;
            }
            if (info) {
                did_work = true;
            }

            if (bytes != 0U) {
                did_work = true;
                s_batch[0] = 'W';
                s_batch[1] = 'D';
                s_batch[2] = 1U;
                s_batch[3] = (uint8_t)(bytes / WEB_RECORD_BYTES);
                s_batch[4] = (uint8_t)(client->seq & 0xFFU);
                s_batch[5] = (uint8_t)(client->seq >> 8);
                s_batch[6] = 0U;
                s_batch[7] = 0U;
                client->seq++;

                const esp_err_t err =
                    send_frame(fd, HTTPD_WS_TYPE_BINARY, s_batch, 8U + bytes);
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "data send failed fd=%d: %s", fd, esp_err_to_name(err));
                    portENTER_CRITICAL(&s_mux);
                    ++s_stats.errors;
                    portEXIT_CRITICAL(&s_mux);
                    client_deactivate(i);
                    continue;
                }
                portENTER_CRITICAL(&s_mux);
                s_stats.sent += bytes / WEB_RECORD_BYTES;
                ++s_stats.batches;
                portEXIT_CRITICAL(&s_mux);
            }

            const int64_t now_us = esp_timer_get_time();
            if (now_us - client->last_stats_us >= WEB_STATS_INTERVAL_US) {
                client->last_stats_us = now_us;
                if (!send_stats(fd)) {
                    client_deactivate(i);
                    continue;
                }
                did_work = true;
            }
        }

        const int64_t now_us = esp_timer_get_time();
        if (!did_work) {
            vTaskDelay(1);
        } else if (now_us - last_yield_us >= 100000) {
            last_yield_us = now_us;
            vTaskDelay(1);
        }
    }
}

esp_err_t web_stream_start(httpd_handle_t server)
{
    if (server == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    s_server = server;
    if (s_clients[0].ring != NULL) {
        return ESP_OK;
    }
    for (uint8_t i = 0U; i < WEB_MAX_CLIENTS; ++i) {
        s_clients[i].ring = heap_caps_malloc(
            WEB_CLIENT_RING_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_clients[i].ring == NULL) {
            ESP_LOGE(TAG, "no PSRAM for web client %u ring", (unsigned)i);
            for (uint8_t j = 0U; j < WEB_MAX_CLIENTS; ++j) {
                free(s_clients[j].ring);
                s_clients[j].ring = NULL;
            }
            return ESP_ERR_NO_MEM;
        }
        s_clients[i].fd = -1;
        s_clients[i].active = false;
        s_clients[i].connected_us = 0;
        s_clients[i].head = 0U;
        s_clients[i].tail = 0U;
        s_clients[i].seq = 0U;
    }
    const BaseType_t created = xTaskCreatePinnedToCore(
        web_stream_task, "web_stream", 4096, NULL, 3, &s_task, 1);
    if (created != pdPASS) {
        ESP_LOGE(TAG, "failed to create web_stream task");
        for (uint8_t i = 0U; i < WEB_MAX_CLIENTS; ++i) {
            free(s_clients[i].ring);
            s_clients[i].ring = NULL;
        }
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "web stream ready: %u clients x %u B rings, batch=%u records",
             (unsigned)WEB_MAX_CLIENTS, (unsigned)WEB_CLIENT_RING_BYTES,
             (unsigned)WEB_MAX_RECORDS_PER_FRAME);
    return ESP_OK;
}

void web_stream_on_client(int fd)
{
    if (fd < 0) {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    for (uint8_t i = 0U; i < WEB_MAX_CLIENTS; ++i) {
        if (s_clients[i].active && s_clients[i].fd == fd) {
            portEXIT_CRITICAL(&s_mux);
            return;
        }
    }
    int8_t free_index = -1;
    for (uint8_t i = 0U; i < WEB_MAX_CLIENTS; ++i) {
        if (!s_clients[i].active) {
            free_index = (int8_t)i;
            break;
        }
    }
    if (free_index < 0) {
        portEXIT_CRITICAL(&s_mux);
        ESP_LOGW(TAG, "reject fd=%d: all %u live clients busy", fd,
                 (unsigned)WEB_MAX_CLIENTS);
        (void)shutdown(fd, SHUT_RDWR);
        return;
    }
    web_client_t *client = &s_clients[free_index];
    client->fd = fd;
    client->active = true;
    client->send_info = true;
    client->connected_us = esp_timer_get_time();
    client->head = 0U;
    client->tail = 0U;
    client->seq = 0U;
    client->last_stats_us = 0;
    ++s_active_clients;
    const uint8_t active = s_active_clients;
    portEXIT_CRITICAL(&s_mux);
    ESP_LOGI(TAG, "browser connected (fd=%d, slot=%d, %u active)",
             fd, free_index, (unsigned)active);
}

void web_stream_ensure_client(int fd)
{
    bool known = false;
    portENTER_CRITICAL(&s_mux);
    for (uint8_t i = 0U; i < WEB_MAX_CLIENTS; ++i) {
        if (s_clients[i].active && s_clients[i].fd == fd) {
            known = true;
            break;
        }
    }
    portEXIT_CRITICAL(&s_mux);
    if (fd >= 0 && !known) {
        web_stream_on_client(fd);
    }
}

void web_stream_on_disconnect(int fd)
{
    portENTER_CRITICAL(&s_mux);
    for (uint8_t i = 0U; i < WEB_MAX_CLIENTS; ++i) {
        web_client_t *client = &s_clients[i];
        if (client->active && client->fd == fd) {
            client->active = false;
            client->fd = -1;
            client->send_info = false;
            if (s_active_clients > 0U) {
                --s_active_clients;
            }
            const uint8_t active = s_active_clients;
            portEXIT_CRITICAL(&s_mux);
            ESP_LOGI(TAG, "browser disconnected (fd=%d, %u left)",
                     fd, (unsigned)active);
            return;
        }
    }
    portEXIT_CRITICAL(&s_mux);
}

void web_stream_push(const uint8_t record[24])
{
    if (record == NULL || s_clients[0].ring == NULL) {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    bool any = false;
    for (uint8_t i = 0U; i < WEB_MAX_CLIENTS; ++i) {
        web_client_t *client = &s_clients[i];
        if (!client->active) {
            continue;
        }
        any = true;
        if ((client->head - client->tail) + WEB_RECORD_BYTES >
            WEB_CLIENT_RING_BYTES) {
            ++s_stats.dropped;
            continue;
        }
        memcpy(&client->ring[client->head & (WEB_CLIENT_RING_BYTES - 1U)],
               record, WEB_RECORD_BYTES);
        client->head += WEB_RECORD_BYTES;
    }
    if (any) {
        ++s_stats.pushed;
    } else {
        ++s_stats.dropped;
    }
    portEXIT_CRITICAL(&s_mux);
}

void web_stream_get_stats(web_stream_stats_t *stats)
{
    if (stats == NULL) {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    *stats = s_stats;
    portEXIT_CRITICAL(&s_mux);
}
