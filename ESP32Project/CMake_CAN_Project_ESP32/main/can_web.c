#include "can_web.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "can_config.h"
#include "can_tx.h"
#include "auth.h"
#include "esp_log.h"

static const char *TAG = "can_web";

static void url_decode(const char *src, char *dst, size_t dst_len)
{
    size_t j = 0U;
    for (size_t i = 0U; src[i] != '\0' && j + 1U < dst_len; ++i) {
        if (src[i] == '%' && src[i + 1] != '\0' && src[i + 2] != '\0') {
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

static int read_body(httpd_req_t *req, char *body, size_t body_len)
{
    if (req->content_len == 0 || req->content_len >= body_len) {
        return -1;
    }
    size_t received = 0U;
    while (received < (size_t)req->content_len) {
        const int ret = httpd_req_recv(req, body + received,
                                       (size_t)req->content_len - received);
        if (ret <= 0) {
            if (ret == HTTPD_SOCK_ERR_TIMEOUT) {
                continue;
            }
            return -1;
        }
        received += (size_t)ret;
    }
    body[received] = '\0';
    return (int)received;
}

static bool form_value(const char *body, const char *key, char *out, size_t out_len)
{
    char pattern[32];
    snprintf(pattern, sizeof(pattern), "%s=", key);
    const char *p = body;
    while ((p = strstr(p, pattern)) != NULL) {
        if (p == body || p[-1] == '&') {
            p += strlen(pattern);
            const char *end = strchr(p, '&');
            const size_t len = end != NULL ? (size_t)(end - p) : strlen(p);
            char encoded[160];
            if (len >= sizeof(encoded)) {
                return false;
            }
            memcpy(encoded, p, len);
            encoded[len] = '\0';
            url_decode(encoded, out, out_len);
            return true;
        }
        p++;
    }
    return false;
}

static void send_json(httpd_req_t *req, const char *message)
{
    httpd_resp_set_type(req, "application/json");
    (void)httpd_resp_send(req, message, HTTPD_RESP_USE_STRLEN);
}

static void send_error(httpd_req_t *req, const char *message)
{
    char json[192];
    snprintf(json, sizeof(json), "{\"ok\":false,\"error\":\"%s\"}", message);
    httpd_resp_set_status(req, "400 Bad Request");
    send_json(req, json);
}

static bool parse_hex_bytes(const char *text, uint8_t out[8], uint8_t *out_len)
{
    uint8_t count = 0U;
    int high = -1;
    for (const char *p = text; *p != '\0'; ++p) {
        if (*p == ' ' || *p == ':' || *p == '-') {
            continue;
        }
        int value;
        if (*p >= '0' && *p <= '9') {
            value = *p - '0';
        } else if (*p >= 'a' && *p <= 'f') {
            value = *p - 'a' + 10;
        } else if (*p >= 'A' && *p <= 'F') {
            value = *p - 'A' + 10;
        } else {
            return false;
        }
        if (high < 0) {
            high = value;
        } else {
            if (count >= 8U) {
                return false;
            }
            out[count++] = (uint8_t)((high << 4) | value);
            high = -1;
        }
    }
    if (high >= 0) {
        return false;
    }
    *out_len = count;
    return true;
}

static bool parse_frame_spec(const char *spec, uint8_t *channel, bool *extended,
                             bool *remote, uint32_t *can_id, uint8_t *dlc,
                             uint8_t data[8], uint8_t *data_len)
{
    if (spec == NULL || strlen(spec) >= 192U) {
        return false;
    }
    char buffer[192];
    snprintf(buffer, sizeof(buffer), "%s", spec);
    char *save = NULL;
    char *field[6] = {0};
    uint8_t fields = 0U;
    for (char *token = strtok_r(buffer, "|", &save);
         token != NULL && fields < 6U;
         token = strtok_r(NULL, "|", &save)) {
        field[fields++] = token;
    }
    if (fields < 5U) {
        return false;
    }

    const unsigned ch = (unsigned)strtoul(field[0], NULL, 10);
    const unsigned id = (unsigned)strtoul(field[1], NULL, 0);
    const unsigned ext = (unsigned)strtoul(field[2], NULL, 10);
    const unsigned rtr = (unsigned)strtoul(field[3], NULL, 10);
    const unsigned len = (unsigned)strtoul(field[4], NULL, 10);
    if ((ch != 1U && ch != 2U) || ext > 1U || rtr > 1U || len > 8U) {
        return false;
    }
    if ((!ext && id > 0x7FFU) || (ext && id > 0x1FFFFFFFU)) {
        return false;
    }

    uint8_t parsed[8] = {0};
    uint8_t parsed_len = 0U;
    if (fields == 6U && !parse_hex_bytes(field[5], parsed, &parsed_len)) {
        return false;
    }
    if (parsed_len > len) {
        return false;
    }
    if (rtr != 0U) {
        for (uint8_t i = 0U; i < 8U; ++i) {
            if (parsed[i] != 0U) {
                return false;
            }
        }
    }

    *channel = (uint8_t)ch;
    *extended = ext != 0U;
    *remote = rtr != 0U;
    *can_id = id;
    *dlc = (uint8_t)len;
    *data_len = parsed_len;
    memcpy(data, parsed, sizeof(parsed));
    return true;
}

static esp_err_t tx_batch_handler(httpd_req_t *req)
{
    if (!auth_require(req)) {
        return ESP_OK;
    }
    static char body[4096];
    if (read_body(req, body, sizeof(body)) < 0) {
        send_error(req, "invalid body");
        return ESP_OK;
    }
    char confirm_text[8];
    if (!form_value(body, "confirm", confirm_text, sizeof(confirm_text)) ||
        (strcmp(confirm_text, "1") != 0 && strcmp(confirm_text, "true") != 0)) {
        send_error(req, "confirm required");
        return ESP_OK;
    }
    char count_text[8];
    if (!form_value(body, "count", count_text, sizeof(count_text))) {
        send_error(req, "missing count");
        return ESP_OK;
    }
    unsigned count = (unsigned)strtoul(count_text, NULL, 10);
    if (count == 0U || count > 32U) {
        send_error(req, "count must be 1..32");
        return ESP_OK;
    }

    typedef struct {
        uint8_t channel;
        bool extended;
        bool remote;
        uint32_t can_id;
        uint8_t dlc;
        uint8_t data[8];
    } tx_spec_t;
    tx_spec_t specs[32];
    memset(specs, 0, sizeof(specs));

    for (unsigned i = 0U; i < count; ++i) {
        char key[8];
        char value[192];
        snprintf(key, sizeof(key), "f%u", i);
        if (!form_value(body, key, value, sizeof(value))) {
            char message[64];
            snprintf(message, sizeof(message), "missing frame %u", i);
            send_error(req, message);
            return ESP_OK;
        }
        uint8_t data_len = 0U;
        if (!parse_frame_spec(value, &specs[i].channel, &specs[i].extended,
                              &specs[i].remote, &specs[i].can_id, &specs[i].dlc,
                              specs[i].data, &data_len)) {
            char message[64];
            snprintf(message, sizeof(message), "invalid frame %u", i);
            send_error(req, message);
            return ESP_OK;
        }
    }

    char tokens[512];
    size_t token_len = 0U;
    unsigned accepted = 0U;
    for (unsigned i = 0U; i < count; ++i) {
        esp_err_t error = ESP_OK;
        const uint32_t token = can_tx_send(specs[i].channel, specs[i].extended,
                                           specs[i].remote, specs[i].can_id,
                                           specs[i].dlc, specs[i].data, &error);
        if (token == 0U) {
            token_len += (size_t)snprintf(tokens + token_len, sizeof(tokens) - token_len,
                                          "%s0", i == 0U ? "" : ",");
        } else {
            token_len += (size_t)snprintf(tokens + token_len, sizeof(tokens) - token_len,
                                          "%s%lu", i == 0U ? "" : ",",
                                          (unsigned long)token);
            accepted++;
        }
        if (token_len >= sizeof(tokens) - 16U) {
            break;
        }
    }

    char json[768];
    snprintf(json, sizeof(json),
             "{\"ok\":%s,\"count\":%u,\"accepted\":%u,\"tokens\":[%s]}",
             accepted == count ? "true" : "false", count, accepted, tokens);
    send_json(req, json);
    return ESP_OK;
}

static esp_err_t tx_post_handler(httpd_req_t *req)
{
    if (!auth_require(req)) {
        return ESP_OK;
    }
    char body[384];
    if (read_body(req, body, sizeof(body)) < 0) {
        send_error(req, "invalid body");
        return ESP_OK;
    }

    char channel_text[8];
    char id_text[24];
    char ext_text[8];
    char rtr_text[8];
    char dlc_text[8];
    char data_text[64];
    char confirm_text[8];
    if (!form_value(body, "channel", channel_text, sizeof(channel_text)) ||
        !form_value(body, "id", id_text, sizeof(id_text)) ||
        !form_value(body, "dlc", dlc_text, sizeof(dlc_text))) {
        send_error(req, "missing channel/id/dlc");
        return ESP_OK;
    }
    if (!form_value(body, "confirm", confirm_text, sizeof(confirm_text)) ||
        (strcmp(confirm_text, "1") != 0 && strcmp(confirm_text, "true") != 0)) {
        send_error(req, "confirm required");
        return ESP_OK;
    }

    const unsigned channel = (unsigned)strtoul(channel_text, NULL, 10);
    const bool extended = form_value(body, "ext", ext_text, sizeof(ext_text)) &&
                          (strcmp(ext_text, "1") == 0 || strcmp(ext_text, "on") == 0);
    const bool remote = form_value(body, "rtr", rtr_text, sizeof(rtr_text)) &&
                        (strcmp(rtr_text, "1") == 0 || strcmp(rtr_text, "on") == 0);
    const unsigned dlc = (unsigned)strtoul(dlc_text, NULL, 10);
    const uint32_t can_id = (uint32_t)strtoul(id_text, NULL, 0);

    if (channel != 1U && channel != 2U) {
        send_error(req, "channel must be 1 or 2");
        return ESP_OK;
    }
    if (dlc > 8U) {
        send_error(req, "dlc must be 0..8");
        return ESP_OK;
    }
    if ((!extended && can_id > 0x7FFU) || (extended && can_id > 0x1FFFFFFFU)) {
        send_error(req, "id out of range");
        return ESP_OK;
    }

    uint8_t data[8] = {0};
    uint8_t data_len = 0U;
    if (form_value(body, "data", data_text, sizeof(data_text)) &&
        !parse_hex_bytes(data_text, data, &data_len)) {
        send_error(req, "data must be hex bytes");
        return ESP_OK;
    }
    if (data_len > dlc) {
        send_error(req, "data longer than dlc");
        return ESP_OK;
    }
    if (remote) {
        for (uint8_t i = 0U; i < 8U; ++i) {
            if (data[i] != 0U) {
                send_error(req, "RTR data must be empty");
                return ESP_OK;
            }
        }
    }

    esp_err_t error = ESP_OK;
    const uint32_t token = can_tx_send((uint8_t)channel, extended, remote, can_id,
                                       (uint8_t)dlc, data, &error);
    if (token == 0U) {
        char json[192];
        snprintf(json, sizeof(json), "{\"ok\":false,\"error\":\"%s\"}",
                 esp_err_to_name(error));
        send_json(req, json);
        return ESP_OK;
    }

    ESP_LOGI(TAG, "queued ch=%u id=0x%lX dlc=%u token=%lu", channel,
             (unsigned long)can_id, dlc, (unsigned long)token);
    char json[128];
    snprintf(json, sizeof(json), "{\"ok\":true,\"token\":%lu}",
             (unsigned long)token);
    send_json(req, json);
    return ESP_OK;
}

static esp_err_t tx_get_handler(httpd_req_t *req)
{
    uint32_t token = 0U;
    char query[96];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        char value[24];
        if (httpd_query_key_value(query, "token", value, sizeof(value)) == ESP_OK) {
            token = (uint32_t)strtoul(value, NULL, 10);
        }
    }

    can_tx_status_t status;
    const bool valid = can_tx_get_status(token, &status);
    char json[192];
    snprintf(json, sizeof(json),
             "{\"ok\":true,\"valid\":%s,\"token\":%lu,\"status\":%u,\"acked\":%s,\"age_ms\":%lu}",
             valid ? "true" : "false",
             (unsigned long)status.token,
             (unsigned)status.status,
             (valid && status.status == 0U) ? "true" : "false",
             (unsigned long)status.age_ms);
    send_json(req, json);
    return ESP_OK;
}

static esp_err_t config_post_handler(httpd_req_t *req)
{
    if (!auth_require(req)) {
        return ESP_OK;
    }
    char body[192];
    if (read_body(req, body, sizeof(body)) < 0) {
        send_error(req, "invalid body");
        return ESP_OK;
    }
    char confirm_text[8];
    if (!form_value(body, "confirm", confirm_text, sizeof(confirm_text)) ||
        (strcmp(confirm_text, "1") != 0 && strcmp(confirm_text, "true") != 0)) {
        send_error(req, "confirm required");
        return ESP_OK;
    }
    char channel_text[8];
    char bitrate_text[16];
    if (!form_value(body, "channel", channel_text, sizeof(channel_text)) ||
        !form_value(body, "bitrate", bitrate_text, sizeof(bitrate_text))) {
        send_error(req, "missing channel/bitrate");
        return ESP_OK;
    }
    const unsigned channel = (unsigned)strtoul(channel_text, NULL, 10);
    const unsigned bitrate = (unsigned)strtoul(bitrate_text, NULL, 10);
    esp_err_t error = ESP_OK;
    const uint32_t token = can_config_set((uint8_t)channel, bitrate, &error);
    char json[160];
    if (token == 0U) {
        snprintf(json, sizeof(json), "{\"ok\":false,\"error\":\"%s\"}",
                 esp_err_to_name(error));
    } else {
        snprintf(json, sizeof(json), "{\"ok\":true,\"token\":%lu}",
                 (unsigned long)token);
    }
    send_json(req, json);
    return ESP_OK;
}

static esp_err_t config_get_handler(httpd_req_t *req)
{
    can_config_status_t can1;
    can_config_status_t can2;
    (void)can_config_get(1U, &can1);
    (void)can_config_get(2U, &can2);
    char json[384];
    snprintf(json, sizeof(json),
             "{\"ok\":true,\"can1\":{\"bitrate\":%lu,\"status\":%u,\"valid\":%s,\"age_ms\":%lu},"
             "\"can2\":{\"bitrate\":%lu,\"status\":%u,\"valid\":%s,\"age_ms\":%lu}}",
             (unsigned long)can1.bitrate, (unsigned)can1.status,
             can1.valid ? "true" : "false", (unsigned long)can1.age_ms,
             (unsigned long)can2.bitrate, (unsigned)can2.status,
             can2.valid ? "true" : "false", (unsigned long)can2.age_ms);
    send_json(req, json);
    return ESP_OK;
}

esp_err_t can_web_register(httpd_handle_t server)
{
    const httpd_uri_t tx_post = {
        .uri = "/api/can/tx",
        .method = HTTP_POST,
        .handler = tx_post_handler,
    };
    const httpd_uri_t tx_get = {
        .uri = "/api/can/tx",
        .method = HTTP_GET,
        .handler = tx_get_handler,
    };
    const httpd_uri_t tx_batch = {
        .uri = "/api/can/tx/batch",
        .method = HTTP_POST,
        .handler = tx_batch_handler,
    };
    const httpd_uri_t config_post = {
        .uri = "/api/can/config",
        .method = HTTP_POST,
        .handler = config_post_handler,
    };
    const httpd_uri_t config_get = {
        .uri = "/api/can/config",
        .method = HTTP_GET,
        .handler = config_get_handler,
    };
    esp_err_t err = httpd_register_uri_handler(server, &tx_post);
    if (err == ESP_OK) {
        err = httpd_register_uri_handler(server, &tx_get);
    }
    if (err == ESP_OK) {
        err = httpd_register_uri_handler(server, &tx_batch);
    }
    if (err == ESP_OK) {
        err = httpd_register_uri_handler(server, &config_post);
    }
    if (err == ESP_OK) {
        err = httpd_register_uri_handler(server, &config_get);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "register CAN TX web API failed: %s", esp_err_to_name(err));
    }
    return err;
}
