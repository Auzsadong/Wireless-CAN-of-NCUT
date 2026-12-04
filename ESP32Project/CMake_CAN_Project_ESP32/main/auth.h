#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "esp_http_server.h"

/* Anonymous read-only is allowed; these helpers protect mutating APIs. */
bool auth_is_configured(void);
bool auth_session_valid(httpd_req_t *req);
bool auth_require(httpd_req_t *req);
esp_err_t auth_web_register(httpd_handle_t server);
