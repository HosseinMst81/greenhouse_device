#include "greenhouse_http.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_http_client.h"
#include "esp_log.h"

#define GREENHOUSE_HTTP_URL_MAX_LENGTH 256
#define GREENHOUSE_HTTP_RESPONSE_MAX_LENGTH 4096
#define GREENHOUSE_HTTP_CLIENT_BUFFER_SIZE 1024

static const char *TAG = "GREENHOUSE_HTTP";

typedef struct {
    char *body;
    size_t length;
    bool overflow;
} greenhouse_http_response_t;

/*
 * HTTP_EVENT_ON_DATA can be called repeatedly for one response. Keep the
 * chunks in a bounded buffer so the caller logs only a complete body.
 */
static esp_err_t http_event_handler(esp_http_client_event_t *event)
{
    if (event == NULL || event->user_data == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (event->event_id != HTTP_EVENT_ON_DATA || event->data_len <= 0) {
        return ESP_OK;
    }

    greenhouse_http_response_t *response = event->user_data;
    const size_t chunk_length = (size_t)event->data_len;

    if (event->data == NULL ||
        chunk_length > GREENHOUSE_HTTP_RESPONSE_MAX_LENGTH - response->length) {
        response->overflow = true;
        return ESP_OK;
    }

    memcpy(response->body + response->length, event->data, chunk_length);
    response->length += chunk_length;
    response->body[response->length] = '\0';
    return ESP_OK;
}

static bool is_valid_path(const char *path)
{
    if (path == NULL || path[0] != '/' || path[1] == '/') {
        return false;
    }

    for (const unsigned char *character = (const unsigned char *)path;
         *character != '\0'; ++character) {
        /* Reject control characters, spaces, fragments, and backslashes. */
        if (*character <= 0x20 || *character == 0x7f ||
            *character == '#' || *character == '\\') {
            return false;
        }
    }

    return true;
}

esp_err_t greenhouse_http_get(const char *path)
{
    if (!is_valid_path(path)) {
        ESP_LOGE(TAG, "Invalid request path");
        return ESP_ERR_INVALID_ARG;
    }

    const char *base_url = CONFIG_GREENHOUSE_HTTP_BASE_URL;
    const size_t base_url_length = strlen(base_url);
    if (base_url_length == 0 || base_url[base_url_length - 1] == '/') {
        ESP_LOGE(TAG, "Invalid backend base URL configuration");
        return ESP_ERR_INVALID_STATE;
    }

    char url[GREENHOUSE_HTTP_URL_MAX_LENGTH];
    const int url_length = snprintf(url, sizeof(url), "%s%s", base_url, path);
    if (url_length < 0 || (size_t)url_length >= sizeof(url)) {
        ESP_LOGE(TAG, "Request URL exceeds the supported length");
        return ESP_ERR_INVALID_SIZE;
    }

    greenhouse_http_response_t response = {0};
    response.body = calloc(GREENHOUSE_HTTP_RESPONSE_MAX_LENGTH + 1, sizeof(char));
    if (response.body == NULL) {
        ESP_LOGE(TAG, "Unable to allocate response buffer");
        return ESP_ERR_NO_MEM;
    }

    esp_http_client_config_t config = {
        .url = url,
        .event_handler = http_event_handler,
        .user_data = &response,
        .timeout_ms = CONFIG_GREENHOUSE_HTTP_TIMEOUT_MS,
        .buffer_size = GREENHOUSE_HTTP_CLIENT_BUFFER_SIZE,
    };

    ESP_LOGI(TAG, "Sending GET request");
    ESP_LOGI(TAG, "Request URL: %s", url);

    esp_err_t error = ESP_OK;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        ESP_LOGE(TAG, "HTTP client initialization failed");
        error = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    error = esp_http_client_set_method(client, HTTP_METHOD_GET);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Setting HTTP GET method failed: %s", esp_err_to_name(error));
        goto cleanup;
    }

    error = esp_http_client_perform(client);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "HTTP transport/request failed: %s (0x%x)",
                 esp_err_to_name(error), (unsigned int)error);
        goto cleanup;
    }

    const int status_code = esp_http_client_get_status_code(client);
    ESP_LOGI(TAG, "HTTP Status Code: %d", status_code);

    if (response.overflow) {
        ESP_LOGE(TAG, "Response body exceeded the %u-byte limit",
                 (unsigned int)GREENHOUSE_HTTP_RESPONSE_MAX_LENGTH);
        error = ESP_ERR_INVALID_SIZE;
        goto cleanup;
    }

    ESP_LOGI(TAG, "Response Body: %s",
             response.length > 0 ? response.body : "<empty>");

    if (status_code < 200 || status_code >= 300) {
        ESP_LOGE(TAG, "Backend returned non-success HTTP status %d", status_code);
        error = ESP_ERR_INVALID_RESPONSE;
        goto cleanup;
    }

    ESP_LOGI(TAG, "HTTP GET completed successfully");

cleanup:
    if (client != NULL) {
        esp_err_t cleanup_error = esp_http_client_cleanup(client);
        if (cleanup_error != ESP_OK) {
            ESP_LOGW(TAG, "HTTP client cleanup failed: %s",
                     esp_err_to_name(cleanup_error));
            if (error == ESP_OK) {
                error = cleanup_error;
            }
        }
    }
    free(response.body);
    return error;
}
