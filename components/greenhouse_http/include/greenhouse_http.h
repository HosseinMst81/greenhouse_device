#pragma once

#include "esp_err.h"

/**
 * Send an HTTP GET request to the specified endpoint.
 */
esp_err_t greenhouse_http_get(const char *path);