#include "wifi_ap.h"

#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs.h"

#define WIFI_AP_TAG "wifi_ap"
#define NVS_NAMESPACE "wcan"
#define STA_RETRY_US (5LL * 1000LL * 1000LL)

static esp_netif_t *s_ap_netif;
static esp_netif_t *s_sta_netif;
static esp_timer_handle_t s_reconnect_timer;
static bool s_wifi_started;
static bool s_sta_configured;
static bool s_sta_connected;
static char s_sta_ssid[33];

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

static void copy_str(char *dst, size_t dst_len, const char *src)
{
    if (dst == NULL || dst_len == 0U) {
        return;
    }
    size_t len = src != NULL ? strlen(src) : 0U;
    if (len >= dst_len) {
        len = dst_len - 1U;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void reconnect_timer_cb(void *arg)
{
    (void)arg;
    if (s_sta_configured && s_wifi_started) {
        (void)esp_wifi_connect();
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    (void)arg;
    if (event_base == WIFI_EVENT) {
        if (event_id == WIFI_EVENT_STA_CONNECTED) {
            ESP_LOGI(WIFI_AP_TAG, "STA connected to \"%s\"", s_sta_ssid);
        } else if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
            const wifi_event_sta_disconnected_t *disc =
                (const wifi_event_sta_disconnected_t *)event_data;
            s_sta_connected = false;
            if (disc != NULL && disc->reason == WIFI_REASON_NO_AP_FOUND) {
                ESP_LOGW(WIFI_AP_TAG,
                         "STA \"%s\" not found (ESP32-S3 is 2.4 GHz only); not retrying",
                         s_sta_ssid);
                return;
            }
            ESP_LOGW(WIFI_AP_TAG, "STA disconnected (reason=%d), retrying in 5 s",
                     disc != NULL ? disc->reason : -1);
            if (s_sta_configured && s_reconnect_timer != NULL) {
                (void)esp_timer_stop(s_reconnect_timer);
                (void)esp_timer_start_once(s_reconnect_timer, STA_RETRY_US);
            }
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ip_event = (const ip_event_got_ip_t *)event_data;
        s_sta_connected = true;
        ESP_LOGI(WIFI_AP_TAG, "STA got IP " IPSTR " (http://" IPSTR "/)",
                 IP2STR(&ip_event->ip_info.ip), IP2STR(&ip_event->ip_info.ip));
        if (s_reconnect_timer != NULL) {
            (void)esp_timer_stop(s_reconnect_timer);
        }
    }
}

static bool load_sta_credentials(char *ssid, size_t ssid_len, char *password, size_t password_len)
{
    nvs_handle_t handle;
    bool found = false;
    size_t len;

    ssid[0] = '\0';
    password[0] = '\0';
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return false;
    }
    len = ssid_len;
    if (nvs_get_str(handle, "sta_ssid", ssid, &len) == ESP_OK && ssid[0] != '\0') {
        len = password_len;
        if (nvs_get_str(handle, "sta_pass", password, &len) != ESP_OK) {
            password[0] = '\0';
        }
        found = true;
    }
    nvs_close(handle);
    return found;
}

static esp_err_t save_sta_credentials(const char *ssid, const char *password)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    if (ssid == NULL || ssid[0] == '\0') {
        (void)nvs_erase_key(handle, "sta_ssid");
        (void)nvs_erase_key(handle, "sta_pass");
    } else {
        err = nvs_set_str(handle, "sta_ssid", ssid);
        if (err == ESP_OK && password != NULL && password[0] != '\0') {
            err = nvs_set_str(handle, "sta_pass", password);
        }
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

static void apply_sta_config(const char *ssid, const char *password)
{
    wifi_config_t cfg = {0};
    copy_str((char *)cfg.sta.ssid, sizeof(cfg.sta.ssid), ssid);
    if (password != NULL && strlen(password) >= 8U) {
        copy_str((char *)cfg.sta.password, sizeof(cfg.sta.password), password);
        cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    } else {
        cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    }
    (void)esp_wifi_set_config(WIFI_IF_STA, &cfg);
}

esp_err_t wifi_ap_start(void)
{
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    s_ap_netif = esp_netif_create_default_wifi_ap();
    s_sta_netif = esp_netif_create_default_wifi_sta();
    if (s_ap_netif == NULL || s_sta_netif == NULL) {
        ESP_LOGE(WIFI_AP_TAG, "failed to create AP/STA netif");
        return ESP_FAIL;
    }

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init_cfg);
    if (err != ESP_OK) {
        return err;
    }

    (void)esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL);
    (void)esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL);

    const esp_timer_create_args_t timer_args = {
        .callback = &reconnect_timer_cb,
        .name = "sta_reconnect",
    };
    (void)esp_timer_create(&timer_args, &s_reconnect_timer);

    wifi_config_t ap_cfg = {0};
    const char *ssid = CONFIG_APP_WIFI_AP_SSID;
    const char *password = CONFIG_APP_WIFI_AP_PASSWORD;
    copy_str((char *)ap_cfg.ap.ssid, sizeof(ap_cfg.ap.ssid), ssid);
    ap_cfg.ap.ssid_len = (uint8_t)strlen(ssid);
    ap_cfg.ap.channel = CONFIG_APP_WIFI_AP_CHANNEL;
    ap_cfg.ap.max_connection = CONFIG_APP_WIFI_AP_MAX_CLIENTS;
    ap_cfg.ap.pmf_cfg.required = false;
    if (password != NULL && strlen(password) >= 8U) {
        copy_str((char *)ap_cfg.ap.password, sizeof(ap_cfg.ap.password), password);
        ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    } else {
        ap_cfg.ap.authmode = WIFI_AUTH_OPEN;
    }

    err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err == ESP_OK) {
        err = esp_wifi_set_config(WIFI_IF_AP, &ap_cfg);
    }
    if (err != ESP_OK) {
        return err;
    }

    char sta_ssid[33] = {0};
    char sta_password[65] = {0};
    bool have_sta = load_sta_credentials(sta_ssid, sizeof(sta_ssid),
                                         sta_password, sizeof(sta_password));
    if (!have_sta && CONFIG_APP_WIFI_STA_SSID[0] != '\0') {
        copy_str(sta_ssid, sizeof(sta_ssid), CONFIG_APP_WIFI_STA_SSID);
        copy_str(sta_password, sizeof(sta_password), CONFIG_APP_WIFI_STA_PASSWORD);
        (void)save_sta_credentials(sta_ssid, sta_password);
        have_sta = true;
    }
    if (have_sta) {
        copy_str(s_sta_ssid, sizeof(s_sta_ssid), sta_ssid);
        s_sta_configured = true;
        apply_sta_config(sta_ssid, sta_password);
    }

    err = esp_wifi_start();
    if (err != ESP_OK) {
        return err;
    }
    s_wifi_started = true;
    (void)esp_wifi_set_ps(WIFI_PS_NONE);
    (void)esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW20);

    if (s_sta_configured) {
        (void)esp_wifi_connect();
    }

    esp_netif_ip_info_t ap_ip = {0};
    (void)esp_netif_get_ip_info(s_ap_netif, &ap_ip);
    ESP_LOGI(WIFI_AP_TAG,
             "AP SSID=\"%s\" auth=%s channel=%d http://" IPSTR "/",
             ssid,
             ap_cfg.ap.authmode == WIFI_AUTH_OPEN ? "open" : "WPA2",
             ap_cfg.ap.channel,
             IP2STR(&ap_ip.ip));
    if (s_sta_configured) {
        ESP_LOGI(WIFI_AP_TAG, "STA configured for \"%s\" (connecting)", s_sta_ssid);
    } else {
        ESP_LOGI(WIFI_AP_TAG, "STA not configured; AP-only mode");
    }

    return ESP_OK;
}

esp_err_t wifi_set_sta_credentials(const char *ssid, const char *password)
{
    const size_t ssid_len = ssid != NULL ? strlen(ssid) : 0U;
    const size_t password_len = password != NULL ? strlen(password) : 0U;

    if (ssid_len == 0U) {
        (void)save_sta_credentials(NULL, NULL);
        s_sta_configured = false;
        s_sta_connected = false;
        s_sta_ssid[0] = '\0';
        if (s_wifi_started) {
            (void)esp_wifi_disconnect();
        }
        return ESP_OK;
    }
    if (ssid_len > 32U || password_len > 64U ||
        (password_len != 0U && password_len < 8U)) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = save_sta_credentials(ssid, password);
    if (err != ESP_OK) {
        return err;
    }
    copy_str(s_sta_ssid, sizeof(s_sta_ssid), ssid);
    s_sta_configured = true;
    s_sta_connected = false;
    if (!s_wifi_started) {
        return ESP_OK;
    }
    (void)esp_wifi_disconnect();
    apply_sta_config(ssid, password != NULL ? password : "");
    err = esp_wifi_connect();
    ESP_LOGI(WIFI_AP_TAG, "STA credentials saved for \"%s\": %s",
             ssid, esp_err_to_name(err));
    return err;
}

esp_err_t wifi_get_status_json(char *out, size_t out_len)
{
    if (out == NULL || out_len == 0U) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_netif_ip_info_t ap_ip = {0};
    esp_netif_ip_info_t sta_ip = {0};
    if (s_ap_netif != NULL) {
        (void)esp_netif_get_ip_info(s_ap_netif, &ap_ip);
    }
    if (s_sta_netif != NULL) {
        (void)esp_netif_get_ip_info(s_sta_netif, &sta_ip);
    }
    char ap_ssid[64];
    char sta_ssid[64];
    json_escape(CONFIG_APP_WIFI_AP_SSID, ap_ssid, sizeof(ap_ssid));
    json_escape(s_sta_ssid, sta_ssid, sizeof(sta_ssid));

    const int len = snprintf(
        out, out_len,
        "{\"ap_ssid\":\"%s\",\"ap_ip\":\"" IPSTR "\","
        "\"sta_configured\":%s,\"sta_connected\":%s,"
        "\"sta_ssid\":\"%s\",\"sta_ip\":\"" IPSTR "\"}",
        ap_ssid,
        IP2STR(&ap_ip.ip),
        s_sta_configured ? "true" : "false",
        s_sta_connected ? "true" : "false",
        sta_ssid,
        IP2STR(&sta_ip.ip));
    return (len > 0 && (size_t)len < out_len) ? ESP_OK : ESP_ERR_NO_MEM;
}
