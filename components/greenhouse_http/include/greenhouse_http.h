#pragma once

#include <stddef.h>

#include "esp_err.h"

/**
 * Send a GET request to a backend endpoint and log its complete response.
 *
 * The path must start with one '/' and is appended to the configured base URL.
 * Response bodies are limited to 4096 bytes. Non-2xx responses return
 * ESP_ERR_INVALID_RESPONSE; transport errors are returned unchanged.
 */
esp_err_t greenhouse_http_get(const char *path);

/**
 * Send a JSON POST request with one caller-supplied HTTP header over HTTPS
 * with certificate verification enabled. Plain HTTP POST requests are refused.
 *
 * The HTTP layer does not interpret the response status: on a completed
 * exchange it returns ESP_OK and copies the status and response body to the
 * caller. The response body must fit in response_body_size bytes, including
 * its terminating NUL. The response body is limited internally to 4096 bytes.
 */
esp_err_t greenhouse_http_post_json(const char *path,
                                     const char *json_body,
                                     const char *header_name,
                                     const char *header_value,
                                     int *status_code,
                                     char *response_body,
                                     size_t response_body_size);
