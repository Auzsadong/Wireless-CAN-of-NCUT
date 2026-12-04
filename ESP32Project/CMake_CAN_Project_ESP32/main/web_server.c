#include "web_server.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

#include "web_stream.h"
#include "wifi_ap.h"
#include "sd_web.h"
#include "can_web.h"
#include "auth.h"

static const char *TAG = "web_server";

extern const uint8_t index_html_start[] asm("_binary_index_html_start");
extern const uint8_t index_html_end[] asm("_binary_index_html_end");

static esp_err_t index_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "GET /");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)index_html_start, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t stats_handler(httpd_req_t *req)
{
    web_stream_stats_t stats;
    web_stream_get_stats(&stats);
    char json[256];
    const int len = snprintf(
        json, sizeof(json),
        "{\"pushed\":%u,\"sent\":%u,\"dropped\":%u,\"batches\":%u,\"errors\":%u}",
        (unsigned)stats.pushed,
        (unsigned)stats.sent,
        (unsigned)stats.dropped,
        (unsigned)stats.batches,
        (unsigned)stats.errors);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json, len > 0 ? (size_t)len : 0U);
}

static esp_err_t wifi_get_handler(httpd_req_t *req)
{
    ESP_LOGI(TAG, "GET /api/wifi");
    char json[768];
    const esp_err_t err = wifi_get_status_json(json, sizeof(json));
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "wifi status unavailable");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
}

static void url_decode(const char *src, char *dst, size_t dst_len)
{
    size_t j = 0U;
    for (size_t i = 0U; src[i] != '\0' && j + 1U < dst_len; ++i) {
        if (src[i] == '%' && isxdigit((unsigned char)src[i + 1]) &&
            isxdigit((unsigned char)src[i + 2])) {
            const char hex[3] = {src[i + 1], src[i + 2], '\0'};
            dst[j++] = (char)strtol(hex, NULL, 16);
            i += 2U;
        } else if (src[i] == '+') {
            dst[j++] = ' ';
        } else {
            dst[j++] = src[i];
        }
    }
    dst[j] = '\0';
}

static esp_err_t wifi_post_handler(httpd_req_t *req)
{
    if (!auth_require(req)) {
        return ESP_OK;
    }
    ESP_LOGI(TAG, "POST /api/wifi (%d bytes)", (int)req->content_len);
    char body[384];
    if (req->content_len == 0 || req->content_len >= sizeof(body)) {
        return httpd_resp_send_err(req, HTTPD_413_CONTENT_TOO_LARGE,
                                   "request body too large");
    }

    size_t received = 0U;
    while (received < (size_t)req->content_len) {
        const int ret = httpd_req_recv(req, body + received,
                                       (size_t)req->content_len - received);
        if (ret <= 0) {
            if (ret == HTTPD_SOCK_ERR_TIMEOUT) {
                continue;
            }
            return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                       "recv failed");
        }
        received += (size_t)ret;
    }
    body[received] = '\0';

    char ssid[33] = {0};
    char password[65] = {0};
    char *save = NULL;
    for (char *token = strtok_r(body, "&", &save);
         token != NULL;
         token = strtok_r(NULL, "&", &save)) {
        char *eq = strchr(token, '=');
        if (eq == NULL) {
            continue;
        }
        *eq = '\0';
        if (strcmp(token, "ssid") == 0) {
            url_decode(eq + 1, ssid, sizeof(ssid));
        } else if (strcmp(token, "password") == 0) {
            url_decode(eq + 1, password, sizeof(password));
        }
    }
    if (ssid[0] == '\0') {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing ssid");
    }
    const esp_err_t err = wifi_set_sta_credentials(ssid, password);

    char response[128];
    const int len = snprintf(response, sizeof(response),
                             "{\"ok\":%s,\"error\":\"%s\"}",
                             err == ESP_OK ? "true" : "false",
                             esp_err_to_name(err));
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, response, len > 0 ? (size_t)len : 0U);
}

static esp_err_t ws_post_handshake(httpd_req_t *req)
{
    const int fd = httpd_req_to_sockfd(req);
    ESP_LOGI(TAG, "WS post-handshake fd=%d", fd);
    web_stream_on_client(fd);
    return ESP_OK;
}

static esp_err_t ws_handler(httpd_req_t *req)
{
    const int fd = httpd_req_to_sockfd(req);
    ESP_LOGI(TAG, "WS request method=%d uri=%s fd=%d",
             (int)req->method, req->uri != NULL ? req->uri : "?", fd);

    /* In IDF 6.1 the handshake can complete before the URI handler runs; the
     * handler may then see the socket with method 0. Bind on any /ws call. */
    web_stream_ensure_client(fd);

    if (req->method == HTTP_GET) {
        ESP_LOGI(TAG, "WS handshake fd=%d", fd);
    }
    return ESP_OK;
}

esp_err_t web_server_start(httpd_handle_t *server_out)
{
    httpd_handle_t server = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();

    config.server_port = 80;
    config.max_open_sockets = 7;
    config.max_uri_handlers = 24;
    config.lru_purge_enable = true;
    config.stack_size = 8192;
    /* SD writer is priority 4; HTTP/WS must stay below it. */
    config.task_priority = 3;

    esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start: %s", esp_err_to_name(err));
        return err;
    }

    const httpd_uri_t index_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = index_handler,
        .user_ctx = NULL,
    };
    const httpd_uri_t stats_uri = {
        .uri = "/api/stats",
        .method = HTTP_GET,
        .handler = stats_handler,
        .user_ctx = NULL,
    };
    const httpd_uri_t wifi_get_uri = {
        .uri = "/api/wifi",
        .method = HTTP_GET,
        .handler = wifi_get_handler,
        .user_ctx = NULL,
    };
    const httpd_uri_t wifi_post_uri = {
        .uri = "/api/wifi",
        .method = HTTP_POST,
        .handler = wifi_post_handler,
        .user_ctx = NULL,
    };
    const httpd_uri_t ws_uri = {
        .uri = "/ws",
        .method = HTTP_GET,
        .handler = ws_handler,
        .user_ctx = NULL,
        .is_websocket = true,
        .handle_ws_control_frames = false,
#if CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT
        .ws_post_handshake_cb = ws_post_handshake,
#endif
    };

    if ((err = httpd_register_uri_handler(server, &index_uri)) != ESP_OK ||
        (err = httpd_register_uri_handler(server, &stats_uri)) != ESP_OK ||
        (err = httpd_register_uri_handler(server, &wifi_get_uri)) != ESP_OK ||
        (err = httpd_register_uri_handler(server, &wifi_post_uri)) != ESP_OK ||
        (err = httpd_register_uri_handler(server, &ws_uri)) != ESP_OK) {
        ESP_LOGE(TAG, "register uri: %s", esp_err_to_name(err));
        httpd_stop(server);
        return err;
    }
    if ((err = sd_web_register(server)) != ESP_OK) {
        httpd_stop(server);
        return err;
    }
    if ((err = can_web_register(server)) != ESP_OK) {
        httpd_stop(server);
        return err;
    }
    if ((err = auth_web_register(server)) != ESP_OK) {
        httpd_stop(server);
        return err;
    }

    if (server_out != NULL) {
        *server_out = server;
    }
    ESP_LOGI(TAG, "HTTP monitor ready: http://192.168.4.1/ (ws /ws)");
    return ESP_OK;
}
