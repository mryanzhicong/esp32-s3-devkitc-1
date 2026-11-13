#pragma once
#include "app/settings.h"
#include "esp_http_server.h"

namespace Control {
void update(Settings::Values &settings);
esp_err_t state(httpd_req_t *request);
esp_err_t command(httpd_req_t *request, const char *body);
}
