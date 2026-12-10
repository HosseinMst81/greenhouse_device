#include "greenhouse_http.h"

#include <stdio.h>

#include "esp_log.h"
#include "esp_http_client.h"

#define BACKEND_BASE_URL "http://10.50.10.113:3001"

static const char *TAG = "GREENHOUSE_HTTP";

/*
 * HTTP event handler.
 * Receives response data from the server.
 */
static esp_err_t http_event_handler(
    esp_http_client_event_t *event
) {
    switch (event->event_id) {

        case HTTP_EVENT_ON_CONNECTED:
            ESP_LOGI(TAG, "HTTP connection established");
            break;

        case HTTP_EVENT_ON_DATA:
            ESP_LOGI(TAG, "Response body:");

            if (event->data && event->data_len > 0) {
                printf("%.*s\n",
                    event->data_len,
                    (char *)event->data
                );
            }
            break;

        case HTTP_EVENT_ON_FINISH:
            ESP_LOGI(TAG, "HTTP request finished");
            break;

        case HTTP_EVENT_DISCONNECTED:
            ESP_LOGI(TAG, "HTTP disconnected");
            break;

        default:
            break;
    }

    return ESP_OK;
}

esp_err_t greenhouse_http_get(const char *path) {

    if (path == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    char url[256];

    int written = snprintf(
        url,
        sizeof(url),
        "%s%s",
        BACKEND_BASE_URL,
        path
    );

    if (written < 0 || written >= sizeof(url)) {
        ESP_LOGE(TAG, "URL is too long");
        return ESP_ERR_INVALID_ARG;
    }

    ESP_LOGI(TAG, "Sending GET request: %s", url);

    esp_http_client_config_t config = {
        .url = url,
        .event_handler = http_event_handler,
        .timeout_ms = 10000,
        .buffer_size = 1024,
    };

    esp_http_client_handle_t client =
        esp_http_client_init(&config);

    if (client == NULL) {
        ESP_LOGE(TAG, "Failed to initialize HTTP client");
        return ESP_FAIL;
    }

    esp_err_t err = esp_http_client_perform(client);

    if (err == ESP_OK) {

        int status_code =
            esp_http_client_get_status_code(client);

        ESP_LOGI(
            TAG,
            "HTTP Status Code: %d",
            status_code
        );

        if (status_code >= 200 && status_code < 300) {
            ESP_LOGI(TAG, "HTTP request successful");
        } else {
            ESP_LOGW(TAG, "Server returned an HTTP error");
            err = ESP_FAIL;
        }

    } else {
        ESP_LOGE(
            TAG,
            "HTTP request failed: %s",
            esp_err_to_name(err)
        );
    }

    esp_http_client_cleanup(client);

    return err;
}