#pragma once
#include <stdint.h>
#include "esp_http_server.h"

void panel_history_init(void);
void panel_history_tick(uint64_t now_ms);
esp_err_t panel_live_get(httpd_req_t *request);
esp_err_t panel_history_get(httpd_req_t *request);
