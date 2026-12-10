#pragma once

#include "esp_err.h"

/**
 * Send a GET request to a backend endpoint and log its complete response.
 *
 * The path must start with one '/' and is appended to the configured base URL.
 * Response bodies are limited to 4096 bytes. Non-2xx responses return
 * ESP_ERR_INVALID_RESPONSE; transport errors are returned unchanged.
 */
esp_err_t greenhouse_http_get(const char *path);
