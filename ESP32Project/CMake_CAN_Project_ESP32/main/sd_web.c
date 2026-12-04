#include "sd_web.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"

#include "sd_logger.h"
#include "time_sync.h"
#include "auth.h"

static const char *TAG = "sd_web";

static void json_escape(const char *in, char *out, size_t out_len)
{
    size_t j = 0U;
    if (out_len == 0U) {
        return;
    }
    for (size_t i = 0U; in != NULL && in[i] != '\0' && j + 1U < out_len; ++i) {
        const char c = in[i];
        if (c == '"' || c == '\\') {
            if (j + 2U >= out_len) {
                break;
            }
            out[j++] = '\\';
            out[j++] = c;
        } else if ((unsigned char)c >= 0x20U) {
            out[j++] = c;
        }
    }
    out[j] = '\0';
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

static bool query_value(httpd_req_t *req, const char *key, char *out, size_t out_len)
{
    char query[192];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) {
        return false;
    }
    char value[128];
    if (httpd_query_key_value(query, key, value, sizeof(value)) != ESP_OK) {
        return false;
    }
    url_decode(value, out, out_len);
    return true;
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

static esp_err_t send_json_error(httpd_req_t *req, const char *message)
{
    char json[160];
    const int len = snprintf(json, sizeof(json), "{\"ok\":false,\"error\":\"%s\"}", message);
    httpd_resp_set_status(req, "400 Bad Request");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, json, len > 0 ? (size_t)len : 0U);
}

static esp_err_t folders_handler(httpd_req_t *req)
{
    sd_logger_stats_t stats;
    sd_logger_get_stats(&stats);
    uint64_t total = 0U;
    uint64_t free_space = 0U;
    if (sd_logger_fs_lock(1000)) {
        (void)esp_vfs_fat_info("/sdcard", &total, &free_space);
        sd_logger_fs_unlock();
    }

    sd_folder_info_t *folders = heap_caps_malloc(
        192U * sizeof(sd_folder_info_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (folders == NULL) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    }
    const int count = sd_logger_list_folders(folders, 192);

    char current[96];
    json_escape(stats.current_file, current, sizeof(current));

    httpd_resp_set_type(req, "application/json");
    char header[512];
    const int header_len = snprintf(
        header, sizeof(header),
        "{\"mounted\":%s,\"card_present\":%s,\"fault\":%s,\"time_valid\":%s,"
        "\"card_mb\":%u,\"quota_percent\":%u,\"quota_bytes\":%" PRIu64 ","
        "\"data_bytes\":%" PRIu64 ",\"free_bytes\":%" PRIu64 ","
        "\"current\":\"%s\",\"folders\":[",
        stats.mounted ? "true" : "false",
        stats.card_present ? "true" : "false",
        stats.fault ? "true" : "false",
        stats.time_valid ? "true" : "false",
        (unsigned)stats.card_mb,
        (unsigned)stats.quota_percent,
        stats.quota_bytes,
        stats.data_bytes,
        free_space,
        current);
    if (header_len <= 0 || httpd_resp_send_chunk(req, header, (size_t)header_len) != ESP_OK) {
        free(folders);
        return ESP_FAIL;
    }

    for (int i = 0; i < count; ++i) {
        char name[32];
        json_escape(folders[i].name, name, sizeof(name));
        char line[160];
        const int len = snprintf(
            line, sizeof(line),
            "%s{\"name\":\"%s\",\"files\":%u,\"bytes\":%" PRIu64 ",\"time_valid\":%s}",
            i == 0 ? "" : ",",
            name,
            (unsigned)folders[i].files,
            folders[i].bytes,
            folders[i].time_valid ? "true" : "false");
        if (len <= 0 || httpd_resp_send_chunk(req, line, (size_t)len) != ESP_OK) {
            free(folders);
            return ESP_FAIL;
        }
    }
    free(folders);

    const char *tail = count >= 192 ? "],\"truncated\":true}" : "],\"truncated\":false}";
    (void)httpd_resp_send_chunk(req, tail, strlen(tail));
    (void)httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t files_handler(httpd_req_t *req)
{
    char folder[16] = {0};
    if (!query_value(req, "folder", folder, sizeof(folder))) {
        folder[0] = '\0';
    }

    sd_file_info_t *files = heap_caps_malloc(
        128U * sizeof(sd_file_info_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (files == NULL) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    }
    const int count = sd_logger_list_files_in_folder(folder, files, 128);

    httpd_resp_set_type(req, "application/json");
    char escaped_folder[32];
    json_escape(folder, escaped_folder, sizeof(escaped_folder));
    char header[160];
    const int header_len = snprintf(header, sizeof(header),
                                    "{\"folder\":\"%s\",\"files\":[", escaped_folder);
    if (header_len <= 0 || httpd_resp_send_chunk(req, header, (size_t)header_len) != ESP_OK) {
        free(files);
        return ESP_FAIL;
    }

    for (int i = 0; i < count; ++i) {
        char name[96];
        char file_folder[32];
        json_escape(files[i].name, name, sizeof(name));
        json_escape(files[i].folder, file_folder, sizeof(file_folder));
        char line[320];
        const int len = snprintf(
            line, sizeof(line),
            "%s{\"name\":\"%s\",\"folder\":\"%s\",\"size\":%" PRIu64
            ",\"records\":%" PRIu64 ",\"active\":%s,\"time_valid\":%s}",
            i == 0 ? "" : ",",
            name,
            file_folder,
            files[i].size,
            files[i].records,
            files[i].active ? "true" : "false",
            files[i].time_valid ? "true" : "false");
        if (len <= 0 || httpd_resp_send_chunk(req, line, (size_t)len) != ESP_OK) {
            free(files);
            return ESP_FAIL;
        }
    }
    free(files);

    const char *tail = count >= 128 ? "],\"truncated\":true}" : "],\"truncated\":false}";
    (void)httpd_resp_send_chunk(req, tail, strlen(tail));
    (void)httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t download_handler(httpd_req_t *req)
{
    char name[48];
    if (!query_value(req, "name", name, sizeof(name))) {
        return send_json_error(req, "missing name");
    }

    uint64_t size = 0U;
    sd_reader_t *reader = sd_logger_open_reader(name, &size);
    if (reader == NULL) {
        return send_json_error(req, "file not found");
    }

    const char *base = strrchr(name, '/');
    base = base != NULL ? base + 1 : name;
    char disposition[96];
    snprintf(disposition, sizeof(disposition), "attachment; filename=\"%s\"", base);

    uint8_t *buffer = heap_caps_malloc(8192U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buffer == NULL) {
        sd_logger_close_reader(reader);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    }

    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Content-Disposition", disposition);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    esp_err_t result = ESP_OK;
    for (;;) {
        const size_t read = sd_logger_read_reader(reader, buffer, 8192U);
        if (read == 0U) {
            break;
        }
        result = httpd_resp_send_chunk(req, (const char *)buffer, read);
        if (result != ESP_OK) {
            break;
        }
    }
    free(buffer);
    sd_logger_close_reader(reader);
    if (result == ESP_OK) {
        (void)httpd_resp_send_chunk(req, NULL, 0);
    }
    ESP_LOGI(TAG, "download %s (%" PRIu64 " bytes): %s", name, size, esp_err_to_name(result));
    return result;
}

#define ZIP_MAX_ENTRIES 128U
#define ZIP_IO_CHUNK 8192U

typedef struct {
    char name[48];
    uint16_t name_len;
    uint32_t crc;
    uint32_t size;
    uint32_t local_offset;
} zip_entry_t;

static uint32_t s_zip_crc_table[256];
static bool s_zip_crc_ready;

static void zip_crc_init(void)
{
    if (s_zip_crc_ready) {
        return;
    }
    for (uint32_t i = 0U; i < 256U; ++i) {
        uint32_t value = i;
        for (unsigned bit = 0U; bit < 8U; ++bit) {
            value = (value & 1U) != 0U ? (0xEDB88320U ^ (value >> 1)) : (value >> 1);
        }
        s_zip_crc_table[i] = value;
    }
    s_zip_crc_ready = true;
}

static uint32_t zip_crc_update(uint32_t crc, const uint8_t *data, size_t length)
{
    for (size_t i = 0U; i < length; ++i) {
        crc = s_zip_crc_table[(crc ^ data[i]) & 0xFFU] ^ (crc >> 8);
    }
    return crc;
}

static void zip_put16(uint8_t *out, uint16_t value)
{
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
}

static void zip_put32(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
    out[2] = (uint8_t)(value >> 16);
    out[3] = (uint8_t)(value >> 24);
}

static void zip_dos_stamp(uint16_t *date, uint16_t *time_value)
{
    time_t now = time(NULL);
    struct tm local;
    if (now == (time_t)-1 || localtime_r(&now, &local) == NULL || local.tm_year < 80) {
        *date = (uint16_t)((1U << 5) | 1U);
        *time_value = 0U;
        return;
    }
    *date = (uint16_t)(((local.tm_year + 1900 - 1980) & 0x7F) << 9 |
                       ((local.tm_mon + 1) & 0x0F) << 5 |
                       (local.tm_mday & 0x1F));
    *time_value = (uint16_t)((local.tm_hour & 0x1F) << 11 |
                            (local.tm_min & 0x3F) << 5 |
                            ((local.tm_sec / 2) & 0x1F));
}

static esp_err_t zip_send(httpd_req_t *req, const void *data, size_t length)
{
    return httpd_resp_send_chunk(req, (const char *)data, length);
}

static void zip_free_names(zip_entry_t *entries)
{
    if (entries != NULL) {
        heap_caps_free(entries);
    }
}

static esp_err_t download_batch_handler(httpd_req_t *req)
{
    if (req->content_len <= 0 || req->content_len > 8192) {
        return send_json_error(req, "batch body too large");
    }

    char *body = heap_caps_malloc((size_t)req->content_len + 1U,
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (body == NULL) {
        body = malloc((size_t)req->content_len + 1U);
    }
    zip_entry_t *entries = heap_caps_calloc(ZIP_MAX_ENTRIES, sizeof(*entries),
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (entries == NULL) {
        entries = calloc(ZIP_MAX_ENTRIES, sizeof(*entries));
    }
    if (body == NULL || entries == NULL) {
        free(body);
        zip_free_names(entries);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    }

    size_t received = 0U;
    while (received < (size_t)req->content_len) {
        const int ret = httpd_req_recv(req, body + received,
                                       (size_t)req->content_len - received);
        if (ret <= 0) {
            if (ret == HTTPD_SOCK_ERR_TIMEOUT) {
                continue;
            }
            free(body);
            zip_free_names(entries);
            return send_json_error(req, "invalid body");
        }
        received += (size_t)ret;
    }
    body[received] = '\0';

    size_t count = 0U;
    const char *cursor = body;
    while ((cursor = strstr(cursor, "name=")) != NULL) {
        if (cursor != body && cursor[-1] != '&') {
            cursor += 5;
            continue;
        }
        const char *value = cursor + 5;
        const char *end = strchr(value, '&');
        const size_t encoded_len = end != NULL ? (size_t)(end - value) : strlen(value);
        if (encoded_len == 0U || encoded_len >= 160U) {
            cursor = value + encoded_len;
            continue;
        }
        char encoded[160];
        memcpy(encoded, value, encoded_len);
        encoded[encoded_len] = '\0';
        if (count >= ZIP_MAX_ENTRIES) {
            free(body);
            zip_free_names(entries);
            return send_json_error(req, "too many files");
        }
        url_decode(encoded, entries[count].name, sizeof(entries[count].name));
        if (entries[count].name[0] == '\0') {
            cursor = value + encoded_len;
            continue;
        }
        entries[count].name_len = (uint16_t)strlen(entries[count].name);
        ++count;
        cursor = value + encoded_len;
    }

    if (count == 0U) {
        free(body);
        zip_free_names(entries);
        return send_json_error(req, "no files selected");
    }

    uint64_t total_size = 0U;
    size_t kept = 0U;
    for (size_t i = 0U; i < count; ++i) {
        uint64_t size = 0U;
        sd_reader_t *reader = sd_logger_open_reader(entries[i].name, &size);
        if (reader == NULL) {
            /* The quota cleanup or log rotation can remove a file between the
             * listing request and the batch download. Keep the rest rather
             * than failing the whole 128-file batch with HTTP 400. */
            continue;
        }
        sd_logger_close_reader(reader);
        if (size > 0xFFFFFFFFULL) {
            free(body);
            zip_free_names(entries);
            return send_json_error(req, "file too large for ZIP32");
        }
        total_size += size;
        if (total_size > 0xFFFFFFFFULL - (1024ULL * 1024ULL)) {
            free(body);
            zip_free_names(entries);
            return send_json_error(req, "batch exceeds ZIP32 limit");
        }
        if (kept != i) {
            entries[kept] = entries[i];
        }
        ++kept;
    }
    count = kept;
    if (count == 0U) {
        free(body);
        zip_free_names(entries);
        return send_json_error(req, "no files selected");
    }

    uint8_t *io = heap_caps_malloc(ZIP_IO_CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (io == NULL) {
        io = malloc(ZIP_IO_CHUNK);
    }
    if (io == NULL) {
        free(body);
        zip_free_names(entries);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    }

    char archive_name[64];
    const time_t now = time(NULL);
    struct tm local;
    if (now != (time_t)-1 && localtime_r(&now, &local) != NULL) {
        (void)strftime(archive_name, sizeof(archive_name),
                       "WCAN_batch_%Y%m%d_%H%M%S.zip", &local);
    } else {
        (void)snprintf(archive_name, sizeof(archive_name), "WCAN_batch.zip");
    }
    char disposition[128];
    (void)snprintf(disposition, sizeof(disposition),
                   "attachment; filename=\"%s\"", archive_name);
    httpd_resp_set_type(req, "application/zip");
    httpd_resp_set_hdr(req, "Content-Disposition", disposition);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    zip_crc_init();
    uint16_t dos_date = 0U;
    uint16_t dos_time = 0U;
    zip_dos_stamp(&dos_date, &dos_time);
    uint64_t archive_pos = 0U;
    esp_err_t result = ESP_OK;

    for (size_t i = 0U; i < count && result == ESP_OK; ++i) {
        uint64_t declared_size = 0U;
        sd_reader_t *reader = sd_logger_open_reader(entries[i].name, &declared_size);
        if (reader == NULL) {
            result = ESP_FAIL;
            break;
        }
        (void)declared_size;
        entries[i].local_offset = (uint32_t)archive_pos;
        uint8_t local[30];
        memset(local, 0, sizeof(local));
        zip_put32(&local[0], 0x04034B50U);
        zip_put16(&local[4], 20U);
        zip_put16(&local[6], 0x0008U);
        zip_put16(&local[8], 0U);
        zip_put16(&local[10], dos_time);
        zip_put16(&local[12], dos_date);
        zip_put32(&local[14], 0U);
        zip_put32(&local[18], 0U);
        zip_put32(&local[22], 0U);
        zip_put16(&local[26], entries[i].name_len);
        zip_put16(&local[28], 0U);
        if ((result = zip_send(req, local, sizeof(local))) == ESP_OK) {
            result = zip_send(req, entries[i].name, entries[i].name_len);
        }
        if (result != ESP_OK) {
            sd_logger_close_reader(reader);
            break;
        }
        archive_pos += sizeof(local) + entries[i].name_len;

        uint32_t crc = 0xFFFFFFFFU;
        uint64_t actual_size = 0U;
        for (;;) {
            const size_t read = sd_logger_read_reader(reader, io, ZIP_IO_CHUNK);
            if (read == 0U) {
                break;
            }
            crc = zip_crc_update(crc, io, read);
            if ((result = zip_send(req, io, read)) != ESP_OK) {
                break;
            }
            actual_size += read;
            archive_pos += read;
        }
        sd_logger_close_reader(reader);
        if (result != ESP_OK) {
            break;
        }
        if (actual_size > 0xFFFFFFFFULL) {
            result = ESP_FAIL;
            break;
        }
        entries[i].crc = crc ^ 0xFFFFFFFFU;
        entries[i].size = (uint32_t)actual_size;

        uint8_t descriptor[16];
        zip_put32(&descriptor[0], 0x08074B50U);
        zip_put32(&descriptor[4], entries[i].crc);
        zip_put32(&descriptor[8], entries[i].size);
        zip_put32(&descriptor[12], entries[i].size);
        if ((result = zip_send(req, descriptor, sizeof(descriptor))) != ESP_OK) {
            break;
        }
        archive_pos += sizeof(descriptor);
    }

    const uint64_t central_start = archive_pos;
    uint64_t central_size = 0U;
    for (size_t i = 0U; i < count && result == ESP_OK; ++i) {
        uint8_t central[46];
        memset(central, 0, sizeof(central));
        zip_put32(&central[0], 0x02014B50U);
        zip_put16(&central[4], 20U);
        zip_put16(&central[6], 20U);
        zip_put16(&central[8], 0x0008U);
        zip_put16(&central[10], 0U);
        zip_put16(&central[12], dos_time);
        zip_put16(&central[14], dos_date);
        zip_put32(&central[16], entries[i].crc);
        zip_put32(&central[20], entries[i].size);
        zip_put32(&central[24], entries[i].size);
        zip_put16(&central[28], entries[i].name_len);
        zip_put16(&central[30], 0U);
        zip_put16(&central[32], 0U);
        zip_put16(&central[34], 0U);
        zip_put16(&central[36], 0U);
        zip_put32(&central[38], 0U);
        zip_put32(&central[42], entries[i].local_offset);
        if ((result = zip_send(req, central, sizeof(central))) == ESP_OK) {
            result = zip_send(req, entries[i].name, entries[i].name_len);
        }
        if (result != ESP_OK) {
            break;
        }
        central_size += sizeof(central) + entries[i].name_len;
        archive_pos += sizeof(central) + entries[i].name_len;
    }

    if (result == ESP_OK) {
        uint8_t eocd[22];
        memset(eocd, 0, sizeof(eocd));
        zip_put32(&eocd[0], 0x06054B50U);
        zip_put16(&eocd[4], 0U);
        zip_put16(&eocd[6], 0U);
        zip_put16(&eocd[8], (uint16_t)count);
        zip_put16(&eocd[10], (uint16_t)count);
        zip_put32(&eocd[12], (uint32_t)central_size);
        zip_put32(&eocd[16], (uint32_t)central_start);
        zip_put16(&eocd[20], 0U);
        result = zip_send(req, eocd, sizeof(eocd));
    }
    if (result == ESP_OK) {
        (void)httpd_resp_send_chunk(req, NULL, 0);
    }

    free(io);
    free(body);
    zip_free_names(entries);
    ESP_LOGI(TAG, "batch download: %u files, %" PRIu64 " bytes, result=%s",
             (unsigned)count, total_size, esp_err_to_name(result));
    return result;
}

static esp_err_t delete_handler(httpd_req_t *req)
{
    if (!auth_require(req)) {
        return ESP_OK;
    }
    char body[192];
    if (read_body(req, body, sizeof(body)) < 0) {
        return send_json_error(req, "invalid body");
    }
    char name[48];
    if (!form_value(body, "name", name, sizeof(name))) {
        return send_json_error(req, "missing name");
    }

    const esp_err_t err = sd_logger_delete_file(name);
    char json[160];
    const int len = snprintf(json, sizeof(json), "{\"ok\":%s,\"error\":\"%s\"}",
                             err == ESP_OK ? "true" : "false", esp_err_to_name(err));
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, json, len > 0 ? (size_t)len : 0U);
}

static esp_err_t preview_handler(httpd_req_t *req)
{
    char name[48];
    if (!query_value(req, "name", name, sizeof(name))) {
        return send_json_error(req, "missing name");
    }
    char text[16];
    uint32_t offset = 0U;
    uint32_t count = 100U;
    if (query_value(req, "offset", text, sizeof(text))) {
        offset = (uint32_t)strtoul(text, NULL, 10);
    }
    if (query_value(req, "count", text, sizeof(text))) {
        count = (uint32_t)strtoul(text, NULL, 10);
    }
    if (count == 0U) {
        count = 100U;
    }
    if (count > 200U) {
        count = 200U;
    }

    uint8_t *records = heap_caps_malloc((size_t)count * 24U,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (records == NULL) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    }

    size_t length = 0U;
    uint32_t total = 0U;
    const esp_err_t err = sd_logger_preview_file(name, offset, count, records,
                                                 (size_t)count * 24U, &length, &total);
    if (err != ESP_OK) {
        free(records);
        return send_json_error(req, "preview failed");
    }

    httpd_resp_set_type(req, "application/json");
    char header[192];
    const int header_len = snprintf(header, sizeof(header),
                                    "{\"total\":%u,\"offset\":%u,\"records\":[",
                                    (unsigned)total, (unsigned)offset);
    if (header_len <= 0 || httpd_resp_send_chunk(req, header, (size_t)header_len) != ESP_OK) {
        free(records);
        return ESP_FAIL;
    }

    const uint32_t available = (uint32_t)(length / 24U);
    for (uint32_t i = 0U; i < available; ++i) {
        const uint8_t *rec = records + i * 24U;
        const uint32_t can_id = (uint32_t)rec[4] | ((uint32_t)rec[5] << 8) |
                                ((uint32_t)rec[6] << 16) | ((uint32_t)rec[7] << 24);
        const uint64_t timestamp = (uint64_t)rec[8] | ((uint64_t)rec[9] << 8) |
                                   ((uint64_t)rec[10] << 16) | ((uint64_t)rec[11] << 24) |
                                   ((uint64_t)rec[12] << 32) | ((uint64_t)rec[13] << 40) |
                                   ((uint64_t)rec[14] << 48) | ((uint64_t)rec[15] << 56);
        char data[17];
        for (unsigned j = 0U; j < 8U; ++j) {
            snprintf(&data[j * 2U], 3U, "%02X", rec[16U + j]);
        }
        char line[192];
        const int len = snprintf(
            line, sizeof(line),
            "%s{\"ch\":%u,\"ext\":%u,\"rtr\":%u,\"dlc\":%u,\"id\":%u,"
            "\"ts\":%" PRIu64 ",\"data\":\"%s\"}",
            i == 0U ? "" : ",",
            (unsigned)rec[0],
            rec[1] == 1U ? 1U : 0U,
            (rec[2] & 1U) != 0U ? 1U : 0U,
            (unsigned)rec[3],
            (unsigned)can_id,
            timestamp,
            data);
        if (len <= 0 || httpd_resp_send_chunk(req, line, (size_t)len) != ESP_OK) {
            free(records);
            return ESP_FAIL;
        }
    }
    free(records);
    (void)httpd_resp_send_chunk(req, "]}", 2U);
    (void)httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

static void format_local_minute(uint64_t epoch, char *out, size_t out_len)
{
    if (epoch < 1700000000ULL) {
        snprintf(out, out_len, "--");
        return;
    }
    const time_t value = (time_t)epoch;
    struct tm local;
    localtime_r(&value, &local);
    strftime(out, out_len, "%Y-%m-%d %H:%M", &local);
}

static esp_err_t time_handler(httpd_req_t *req)
{
    if (!auth_require(req)) {
        return ESP_OK;
    }
    char body[128];
    if (read_body(req, body, sizeof(body)) < 0) {
        return send_json_error(req, "invalid body");
    }
    char value[32];
    if (!form_value(body, "epoch", value, sizeof(value))) {
        return send_json_error(req, "missing epoch");
    }
    const unsigned long long epoch = strtoull(value, NULL, 10);
    if (epoch < 1700000000ULL) {
        return send_json_error(req, "invalid epoch");
    }
    char force_text[8];
    const bool force = form_value(body, "force", force_text, sizeof(force_text)) &&
                       (strcmp(force_text, "1") == 0 || strcmp(force_text, "true") == 0);
    time_sync_on_browser_epoch(epoch, force);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, "{\"ok\":true}", HTTPD_RESP_USE_STRLEN);
}

static esp_err_t time_status_handler(httpd_req_t *req)
{
    time_sync_status_t status;
    time_sync_get_status(&status);
    char esp_time[24];
    char rtc_time[24];
    format_local_minute((uint64_t)time(NULL), esp_time, sizeof(esp_time));
    format_local_minute(status.rtc_epoch, rtc_time, sizeof(rtc_time));

    char json[512];
    const int length = snprintf(
        json, sizeof(json),
        "{\"esp_epoch\":%lld,\"esp_time\":\"%s\",\"stm32_epoch\":%llu,"
        "\"stm32_time\":\"%s\",\"rtc_valid\":%s,\"rtc_status\":%u,"
        "\"browser_valid\":%s,\"drift_seconds\":%lld,"
        "\"last_set_age_s\":%lld,\"set_count\":%u,\"fail_count\":%u}",
        (long long)time(NULL),
        esp_time,
        (unsigned long long)status.rtc_epoch,
        rtc_time,
        status.rtc_valid ? "true" : "false",
        (unsigned)status.rtc_status,
        status.browser_valid ? "true" : "false",
        (long long)status.drift_seconds,
        status.last_set_age_s == UINT32_MAX ? -1LL : (long long)status.last_set_age_s,
        (unsigned)status.set_count,
        (unsigned)status.fail_count);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, json, length > 0 ? (size_t)length : 0U);
}

#if CONFIG_APP_SD_REPAIR_TEST
static esp_err_t repair_test_handler(httpd_req_t *req)
{
    const char *path = "/sdcard/WCAN_REPAIR.WCN";
    uint8_t data[64 + 24 + 10] = {0};
    memcpy(data, "WCAN", 4);
    data[4] = 1U;
    data[5] = 64U;
    data[12] = 24U;
    data[16] = 1U;
    data[24] = 1U;
    data[64] = 1U;
    data[67] = 8U;
    data[68] = 0x23U;
    data[69] = 0x01U;
    data[72] = 1U;

    FILE *file = fopen(path, "wb");
    if (file == NULL) {
        send_json_error(req, "cannot create test file");
        return ESP_OK;
    }
    const bool ok = fwrite(data, 1U, sizeof(data), file) == sizeof(data);
    (void)fflush(file);
    (void)fsync(fileno(file));
    (void)fclose(file);
    if (!ok) {
        send_json_error(req, "write failed");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, "{\"ok\":true,\"file\":\"WCAN_REPAIR.WCN\"}",
                           HTTPD_RESP_USE_STRLEN);
}
#endif

static esp_err_t power_cycle_handler(httpd_req_t *req)
{
    sd_logger_force_remount();
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, "{\"ok\":true}", HTTPD_RESP_USE_STRLEN);
}

esp_err_t sd_web_register(httpd_handle_t server)
{
    const httpd_uri_t folders_uri = {
        .uri = "/api/sd/folders",
        .method = HTTP_GET,
        .handler = folders_handler,
    };
    const httpd_uri_t files_uri = {
        .uri = "/api/sd/files",
        .method = HTTP_GET,
        .handler = files_handler,
    };
    const httpd_uri_t download_uri = {
        .uri = "/api/sd/download",
        .method = HTTP_GET,
        .handler = download_handler,
    };
    const httpd_uri_t download_batch_uri = {
        .uri = "/api/sd/download_batch",
        .method = HTTP_POST,
        .handler = download_batch_handler,
    };
    const httpd_uri_t delete_uri = {
        .uri = "/api/sd/delete",
        .method = HTTP_POST,
        .handler = delete_handler,
    };
    const httpd_uri_t preview_uri = {
        .uri = "/api/sd/preview",
        .method = HTTP_GET,
        .handler = preview_handler,
    };
    const httpd_uri_t time_uri = {
        .uri = "/api/time",
        .method = HTTP_POST,
        .handler = time_handler,
    };
    const httpd_uri_t time_status_uri = {
        .uri = "/api/time",
        .method = HTTP_GET,
        .handler = time_status_handler,
    };
    const httpd_uri_t power_cycle_uri = {
        .uri = "/api/sd/power_cycle",
        .method = HTTP_POST,
        .handler = power_cycle_handler,
    };
#if CONFIG_APP_SD_REPAIR_TEST
    const httpd_uri_t repair_test_uri = {
        .uri = "/api/sd/repair_test",
        .method = HTTP_POST,
        .handler = repair_test_handler,
    };
#endif

    esp_err_t err;
    if ((err = httpd_register_uri_handler(server, &folders_uri)) != ESP_OK ||
        (err = httpd_register_uri_handler(server, &files_uri)) != ESP_OK ||
        (err = httpd_register_uri_handler(server, &download_uri)) != ESP_OK ||
        (err = httpd_register_uri_handler(server, &download_batch_uri)) != ESP_OK ||
        (err = httpd_register_uri_handler(server, &delete_uri)) != ESP_OK ||
        (err = httpd_register_uri_handler(server, &preview_uri)) != ESP_OK ||
        (err = httpd_register_uri_handler(server, &time_uri)) != ESP_OK ||
        (err = httpd_register_uri_handler(server, &time_status_uri)) != ESP_OK ||
        (err = httpd_register_uri_handler(server, &power_cycle_uri)) != ESP_OK) {
        ESP_LOGE(TAG, "register SD web URI failed: %s", esp_err_to_name(err));
        return err;
    }
#if CONFIG_APP_SD_REPAIR_TEST
    if ((err = httpd_register_uri_handler(server, &repair_test_uri)) != ESP_OK) {
        ESP_LOGE(TAG, "register SD repair test URI failed: %s", esp_err_to_name(err));
        return err;
    }
#endif
    ESP_LOGI(TAG, "SD file web API ready");
    return ESP_OK;
}
