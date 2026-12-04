#pragma once

#include <stddef.h>

#include "esp_err.h"

/* Start AP (+ optional STA if credentials were saved) and mDNS. */
esp_err_t wifi_ap_start(void);

/* Save STA credentials to NVS and (re)connect. Empty ssid clears STA. */
esp_err_t wifi_set_sta_credentials(const char *ssid, const char *password);

/* JSON: AP/STA state, SSID, IP addresses. */
esp_err_t wifi_get_status_json(char *out, size_t out_len);
