#include "auth.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "psa/crypto.h"
#include "nvs.h"
#include "nvs_flash.h"

#define AUTH_NAMESPACE "wcan_auth"
#define AUTH_SALT_BYTES 16U
#define AUTH_HASH_BYTES 32U
#define AUTH_ITERATIONS 20000U
#define AUTH_TOKEN_HEX 65U
#define AUTH_MAX_SESSIONS 4U
#define AUTH_SESSION_TTL_US (8LL * 60LL * 60LL * 1000000LL)
#define AUTH_MAX_PASSWORD 64U
#define AUTH_MAX_FAILURES 5U
#define AUTH_LOCK_US (60LL * 1000000LL)

static const char *TAG = "auth";

typedef struct {
    char token[AUTH_TOKEN_HEX];
    int64_t expires_us;
} auth_session_t;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static auth_session_t s_sessions[AUTH_MAX_SESSIONS];
static bool s_loaded;
static bool s_configured;
static uint8_t s_salt[AUTH_SALT_BYTES];
static uint8_t s_hash[AUTH_HASH_BYTES];
static uint32_t s_iterations = AUTH_ITERATIONS;
static uint32_t s_failures;
static int64_t s_lock_until_us;

static bool auth_load(void)
{
    if (s_loaded) {
        return s_configured;
    }
    s_loaded = true;

    nvs_handle_t handle;
    if (nvs_open(AUTH_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return false;
    }
    size_t salt_len = sizeof(s_salt);
    size_t hash_len = sizeof(s_hash);
    uint32_t iterations = AUTH_ITERATIONS;
    const esp_err_t err = nvs_get_blob(handle, "salt", s_salt, &salt_len);
    const esp_err_t err2 = nvs_get_blob(handle, "hash", s_hash, &hash_len);
    (void)nvs_get_u32(handle, "iter", &iterations);
    nvs_close(handle);

    if (err != ESP_OK || err2 != ESP_OK ||
        salt_len != sizeof(s_salt) || hash_len != sizeof(s_hash) ||
        iterations < 1000U || iterations > 500000U) {
        memset(s_salt, 0, sizeof(s_salt));
        memset(s_hash, 0, sizeof(s_hash));
        return false;
    }
    s_iterations = iterations;
    s_configured = true;
    return true;
}

/* PBKDF2-HMAC-SHA256, one 32-byte block (d = 1), via the public PSA MAC
 * API. ESP-IDF 6.1 no longer exposes the legacy pkcs5 header. */
static bool auth_crypto_ready;

static bool auth_crypto_init(void)
{
    if (!auth_crypto_ready) {
        if (psa_crypto_init() != PSA_SUCCESS) {
            return false;
        }
        auth_crypto_ready = true;
    }
    return true;
}

static bool auth_hash_sha256(const uint8_t *data, size_t length,
                             uint8_t output[AUTH_HASH_BYTES])
{
    size_t output_len = 0U;
    return psa_hash_compute(PSA_ALG_SHA_256, data, length,
                            output, AUTH_HASH_BYTES, &output_len) == PSA_SUCCESS &&
           output_len == AUTH_HASH_BYTES;
}

/* Salted, iterated SHA-256. This is a small local-device password KDF, not
 * PBKDF2: ESP-IDF 6.1's PSA build no longer exposes the legacy pkcs5/HMAC
 * helpers used by earlier drafts. 20k iterations still makes a stolen NVS
 * hash expensive to brute-force for this threat model. */
static bool auth_derive(const char *password, const uint8_t *salt, uint32_t iterations,
                        uint8_t output[AUTH_HASH_BYTES])
{
    if (password == NULL || salt == NULL || iterations == 0U || !auth_crypto_init()) {
        return false;
    }
    const size_t password_len = strlen(password);
    if (password_len == 0U || password_len > AUTH_MAX_PASSWORD) {
        return false;
    }

    uint8_t block[AUTH_HASH_BYTES + AUTH_MAX_PASSWORD];
    memcpy(block, salt, AUTH_SALT_BYTES);
    memcpy(block + AUTH_SALT_BYTES, password, password_len);
    uint8_t hash[AUTH_HASH_BYTES];
    if (!auth_hash_sha256(block, AUTH_SALT_BYTES + password_len, hash)) {
        return false;
    }
    for (uint32_t i = 1U; i < iterations; ++i) {
        memcpy(block, hash, sizeof(hash));
        memcpy(block + sizeof(hash), password, password_len);
        if (!auth_hash_sha256(block, sizeof(hash) + password_len, hash)) {
            return false;
        }
    }
    memcpy(output, hash, sizeof(hash));
    return true;
}
static bool auth_constant_equal(const uint8_t *a, const uint8_t *b, size_t length)
{
    uint8_t diff = 0U;
    for (size_t i = 0U; i < length; ++i) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0U;
}

static bool auth_save(const uint8_t *salt, const uint8_t *hash, uint32_t iterations)
{
    nvs_handle_t handle;
    if (nvs_open(AUTH_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        return false;
    }
    const esp_err_t e1 = nvs_set_blob(handle, "salt", salt, AUTH_SALT_BYTES);
    const esp_err_t e2 = nvs_set_blob(handle, "hash", hash, AUTH_HASH_BYTES);
    const esp_err_t e3 = nvs_set_u32(handle, "iter", iterations);
    const esp_err_t e4 = nvs_commit(handle);
    nvs_close(handle);
    return e1 == ESP_OK && e2 == ESP_OK && e3 == ESP_OK && e4 == ESP_OK;
}

static void auth_make_token(char output[AUTH_TOKEN_HEX])
{
    uint8_t raw[AUTH_HASH_BYTES];
    esp_fill_random(raw, sizeof(raw));
    for (size_t i = 0U; i < sizeof(raw); ++i) {
        snprintf(&output[i * 2U], 3U, "%02x", raw[i]);
    }
    output[AUTH_TOKEN_HEX - 1U] = '\0';
}

static void auth_add_session(const char *token)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    int slot = -1;
    for (size_t i = 0U; i < AUTH_MAX_SESSIONS; ++i) {
        if (s_sessions[i].token[0] == '\0' || s_sessions[i].expires_us <= now) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) {
        slot = 0;
        for (size_t i = 1U; i < AUTH_MAX_SESSIONS; ++i) {
            if (s_sessions[i].expires_us < s_sessions[slot].expires_us) {
                slot = (int)i;
            }
        }
    }
    snprintf(s_sessions[slot].token, sizeof(s_sessions[slot].token), "%s", token);
    s_sessions[slot].expires_us = now + AUTH_SESSION_TTL_US;
    portEXIT_CRITICAL(&s_mux);
}

static bool auth_token_from_request(httpd_req_t *req, char *token, size_t token_len)
{
    const size_t length = httpd_req_get_hdr_value_len(req, "Authorization");
    if (length < 8U || length >= 96U) {
        return false;
    }
    char header[96];
    if (httpd_req_get_hdr_value_str(req, "Authorization", header, sizeof(header)) != ESP_OK) {
        return false;
    }
    if (strncmp(header, "Bearer ", 7U) != 0) {
        return false;
    }
    const char *value = header + 7;
    const size_t value_len = strlen(value);
    if (value_len + 1U > token_len) {
        return false;
    }
    memcpy(token, value, value_len + 1U);
    return true;
}

bool auth_is_configured(void)
{
    return auth_load();
}

bool auth_session_valid(httpd_req_t *req)
{
    if (!auth_load()) {
        return false;
    }
    char token[AUTH_TOKEN_HEX];
    if (!auth_token_from_request(req, token, sizeof(token))) {
        return false;
    }
    const int64_t now = esp_timer_get_time();
    bool valid = false;
    portENTER_CRITICAL(&s_mux);
    for (size_t i = 0U; i < AUTH_MAX_SESSIONS; ++i) {
        if (s_sessions[i].token[0] != '\0' &&
            s_sessions[i].expires_us > now &&
            strcmp(s_sessions[i].token, token) == 0) {
            valid = true;
            break;
        }
    }
    portEXIT_CRITICAL(&s_mux);
    return valid;
}

static void auth_remove_session(httpd_req_t *req)
{
    char token[AUTH_TOKEN_HEX];
    if (!auth_token_from_request(req, token, sizeof(token))) {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    for (size_t i = 0U; i < AUTH_MAX_SESSIONS; ++i) {
        if (strcmp(s_sessions[i].token, token) == 0) {
            s_sessions[i].token[0] = '\0';
            s_sessions[i].expires_us = 0;
        }
    }
    portEXIT_CRITICAL(&s_mux);
}

bool auth_require(httpd_req_t *req)
{
    if (auth_session_valid(req)) {
        return true;
    }
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_type(req, "application/json");
    (void)httpd_resp_send(req, "{\"ok\":false,\"error\":\"auth required\"}",
                          HTTPD_RESP_USE_STRLEN);
    return false;
}

static void send_json(httpd_req_t *req, const char *body)
{
    httpd_resp_set_type(req, "application/json");
    (void)httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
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

static esp_err_t auth_status_handler(httpd_req_t *req)
{
    const bool configured = auth_is_configured();
    const bool valid = auth_session_valid(req);
    char json[160];
    snprintf(json, sizeof(json),
             "{\"ok\":true,\"configured\":%s,\"authenticated\":%s,\"role\":\"%s\"}",
             configured ? "true" : "false", valid ? "true" : "false",
             valid ? "admin" : "");
    send_json(req, json);
    return ESP_OK;
}

static esp_err_t auth_setup_handler(httpd_req_t *req)
{
    if (auth_is_configured()) {
        httpd_resp_set_status(req, "409 Conflict");
        send_json(req, "{\"ok\":false,\"error\":\"already configured\"}");
        return ESP_OK;
    }
    char body[256];
    if (read_body(req, body, sizeof(body)) < 0) {
        send_json(req, "{\"ok\":false,\"error\":\"invalid body\"}");
        return ESP_OK;
    }
    char password[AUTH_MAX_PASSWORD + 1U];
    char confirm[AUTH_MAX_PASSWORD + 1U];
    if (!form_value(body, "password", password, sizeof(password)) ||
        strlen(password) < 8U) {
        send_json(req, "{\"ok\":false,\"error\":\"password must be at least 8 chars\"}");
        return ESP_OK;
    }
    if (!form_value(body, "confirm", confirm, sizeof(confirm)) ||
        strcmp(password, confirm) != 0) {
        send_json(req, "{\"ok\":false,\"error\":\"password confirmation mismatch\"}");
        return ESP_OK;
    }

    uint8_t salt[AUTH_SALT_BYTES];
    uint8_t hash[AUTH_HASH_BYTES];
    esp_fill_random(salt, sizeof(salt));
    if (!auth_derive(password, salt, AUTH_ITERATIONS, hash) ||
        !auth_save(salt, hash, AUTH_ITERATIONS)) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        send_json(req, "{\"ok\":false,\"error\":\"cannot save password\"}");
        return ESP_OK;
    }
    memcpy(s_salt, salt, sizeof(s_salt));
    memcpy(s_hash, hash, sizeof(s_hash));
    s_iterations = AUTH_ITERATIONS;
    s_configured = true;
    s_loaded = true;

    char token[AUTH_TOKEN_HEX];
    auth_make_token(token);
    auth_add_session(token);
    char json[192];
    snprintf(json, sizeof(json), "{\"ok\":true,\"token\":\"%s\",\"role\":\"admin\"}", token);
    send_json(req, json);
    return ESP_OK;
}

static esp_err_t auth_login_handler(httpd_req_t *req)
{
    if (!auth_is_configured()) {
        httpd_resp_set_status(req, "409 Conflict");
        send_json(req, "{\"ok\":false,\"error\":\"setup required\"}");
        return ESP_OK;
    }
    char body[256];
    if (read_body(req, body, sizeof(body)) < 0) {
        send_json(req, "{\"ok\":false,\"error\":\"invalid body\"}");
        return ESP_OK;
    }
    char password[AUTH_MAX_PASSWORD + 1U];
    if (!form_value(body, "password", password, sizeof(password)) || password[0] == '\0') {
        send_json(req, "{\"ok\":false,\"error\":\"missing password\"}");
        return ESP_OK;
    }

    const int64_t now = esp_timer_get_time();
    if (s_lock_until_us > now) {
        httpd_resp_set_status(req, "429 Too Many Requests");
        send_json(req, "{\"ok\":false,\"error\":\"too many attempts\"}");
        return ESP_OK;
    }

    uint8_t hash[AUTH_HASH_BYTES];
    const bool derived = auth_derive(password, s_salt, s_iterations, hash);
    if (!derived || !auth_constant_equal(hash, s_hash, sizeof(hash))) {
        ++s_failures;
        if (s_failures >= AUTH_MAX_FAILURES) {
            s_failures = 0U;
            s_lock_until_us = now + AUTH_LOCK_US;
        }
        ESP_LOGW(TAG, "login failed from client");
        httpd_resp_set_status(req, "401 Unauthorized");
        send_json(req, "{\"ok\":false,\"error\":\"invalid password\"}");
        return ESP_OK;
    }
    s_failures = 0U;
    s_lock_until_us = 0;
    char token[AUTH_TOKEN_HEX];
    auth_make_token(token);
    auth_add_session(token);
    ESP_LOGI(TAG, "admin login successful");
    char json[192];
    snprintf(json, sizeof(json), "{\"ok\":true,\"token\":\"%s\",\"role\":\"admin\"}", token);
    send_json(req, json);
    return ESP_OK;
}

static esp_err_t auth_logout_handler(httpd_req_t *req)
{
    auth_remove_session(req);
    send_json(req, "{\"ok\":true}");
    return ESP_OK;
}

esp_err_t auth_web_register(httpd_handle_t server)
{
    const httpd_uri_t status_uri = {
        .uri = "/api/auth/status",
        .method = HTTP_GET,
        .handler = auth_status_handler,
    };
    const httpd_uri_t login_uri = {
        .uri = "/api/auth/login",
        .method = HTTP_POST,
        .handler = auth_login_handler,
    };
    const httpd_uri_t setup_uri = {
        .uri = "/api/auth/setup",
        .method = HTTP_POST,
        .handler = auth_setup_handler,
    };
    const httpd_uri_t logout_uri = {
        .uri = "/api/auth/logout",
        .method = HTTP_POST,
        .handler = auth_logout_handler,
    };
    esp_err_t err = httpd_register_uri_handler(server, &status_uri);
    if (err == ESP_OK) {
        err = httpd_register_uri_handler(server, &login_uri);
    }
    if (err == ESP_OK) {
        err = httpd_register_uri_handler(server, &setup_uri);
    }
    if (err == ESP_OK) {
        err = httpd_register_uri_handler(server, &logout_uri);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "register auth API failed: %s", esp_err_to_name(err));
    }
    return err;
}
