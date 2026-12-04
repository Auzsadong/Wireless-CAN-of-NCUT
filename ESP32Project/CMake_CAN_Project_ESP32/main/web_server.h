#pragma once

#include "esp_err.h"
#include "esp_http_server.h"

/* HTTP static page + /ws binary stream + /api/stats. */
esp_err_t web_server_start(httpd_handle_t *server_out);
