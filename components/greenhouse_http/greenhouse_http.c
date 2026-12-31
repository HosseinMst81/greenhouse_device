#include "greenhouse_http.h"

#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "greenhouse_wifi.h"

#define GREENHOUSE_HTTP_URL_MAX_LENGTH 256
#define GREENHOUSE_HTTP_RESPONSE_MAX_LENGTH 4096
#define GREENHOUSE_HTTP_CLIENT_BUFFER_SIZE 1024

#if defined(GREENHOUSE_HTTP_CUSTOM_CA_CERT)
extern const uint8_t backend_ca_pem_start[] asm("_binary_backend_ca_pem_start");
#endif

static const char *TAG = "GREENHOUSE_HTTP";

typedef struct {
    char *body;
    size_t length;
    bool overflow;
} greenhouse_http_response_t;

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
        if (*character <= 0x20 || *character == 0x7f ||
            *character == '#' || *character == '\\') {
            return false;
        }
    }
    return true;
}

static bool is_valid_header(const char *name, const char *value)
{
    if (name == NULL || name[0] == '\0' || value == NULL || value[0] == '\0') {
        return false;
    }

    for (const unsigned char *character = (const unsigned char *)name;
         *character != '\0'; ++character) {
        if (*character <= 0x20 || *character >= 0x7f || *character == ':') {
            return false;
        }
    }
    for (const unsigned char *character = (const unsigned char *)value;
         *character != '\0'; ++character) {
        if (*character < 0x20 || *character == 0x7f) {
            return false;
        }
    }
    return true;
}

static esp_err_t build_request_url(const char *path, char *url, size_t url_size,
                                  char *tls_common_name, size_t tls_common_name_size)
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

    const char *scheme_end = strstr(base_url, "://");
    if (scheme_end == NULL) {
        ESP_LOGE(TAG, "Backend base URL has no valid scheme");
        return ESP_ERR_INVALID_STATE;
    }
    const char *host_start = scheme_end + 3;
    const char *authority_end = strpbrk(host_start, ":/");
    if (authority_end == NULL) authority_end = base_url + base_url_length;
    const size_t host_length = (size_t)(authority_end - host_start);
    const bool host_is_ip_literal =
        strspn(host_start, "0123456789.") == host_length ||
        memchr(host_start, ':', host_length) != NULL;
    if (!host_is_ip_literal && tls_common_name != NULL && tls_common_name_size > 0) {
        if (host_length == 0 || host_length >= tls_common_name_size) return ESP_ERR_INVALID_SIZE;
        memcpy(tls_common_name, host_start, host_length);
        tls_common_name[host_length] = '\0';
    }
    static const char mdns_suffix[] = ".local";
    const size_t suffix_length = sizeof(mdns_suffix) - 1U;
    char resolved_ip[16];
    const char *resolved_host = NULL;
    if (host_length > suffix_length && host_length < 254U &&
        strncasecmp(host_start + host_length - suffix_length, mdns_suffix, suffix_length) == 0) {
        char hostname[254];
        memcpy(hostname, host_start, host_length);
        hostname[host_length] = '\0';
        const esp_err_t resolve_error = greenhouse_wifi_resolve_mdns_host(
            hostname, CONFIG_GREENHOUSE_HTTP_TIMEOUT_MS, resolved_ip, sizeof(resolved_ip));
        if (resolve_error != ESP_OK) {
            ESP_LOGW(TAG, "Backend mDNS lookup failed for %s: %s", hostname, esp_err_to_name(resolve_error));
            return resolve_error;
        }
        resolved_host = resolved_ip;
    }

    const int url_length = resolved_host != NULL
        ? snprintf(url, url_size, "%.*s%s%s%s", (int)(host_start - base_url), base_url,
                   resolved_host, authority_end, path)
        : snprintf(url, url_size, "%s%s", base_url, path);
    if (url_length < 0 || (size_t)url_length >= url_size) {
        ESP_LOGE(TAG, "Request URL exceeds the supported length");
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

static esp_err_t perform_request(esp_http_client_method_t method,
                                 const char *path,
                                 const char *json_body,
                                 const char *header_name,
                                 const char *header_value,
                                 int *status_code,
                                 char *response_body,
                                 size_t response_body_size)
{
    char url[GREENHOUSE_HTTP_URL_MAX_LENGTH];
    char tls_common_name[254] = {0};
    esp_err_t error = build_request_url(path, url, sizeof(url), tls_common_name, sizeof(tls_common_name));
    if (error != ESP_OK) {
        return error;
    }

    if (method == HTTP_METHOD_POST &&
        (json_body == NULL || !is_valid_header(header_name, header_value) ||
         status_code == NULL || response_body == NULL || response_body_size == 0)) {
        ESP_LOGE(TAG, "Invalid HTTP POST arguments");
        return ESP_ERR_INVALID_ARG;
    }
    if (method == HTTP_METHOD_POST && strncasecmp(url, "https://", 8) != 0) {
        ESP_LOGE(TAG, "Authenticated HTTP POST requires an HTTPS backend URL");
        return ESP_ERR_INVALID_STATE;
    }
#if !CONFIG_GREENHOUSE_HTTP_VERIFY_TLS
    if (method == HTTP_METHOD_POST) {
        ESP_LOGE(TAG, "Authenticated HTTP POST is disabled because HTTPS certificate verification is disabled");
        return ESP_ERR_INVALID_STATE;
    }
#endif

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
#if CONFIG_GREENHOUSE_HTTP_VERIFY_TLS && defined(GREENHOUSE_HTTP_CUSTOM_CA_CERT)
        .cert_pem = (const char *)backend_ca_pem_start,
#elif CONFIG_GREENHOUSE_HTTP_VERIFY_TLS
        .crt_bundle_attach = esp_crt_bundle_attach,
#endif
#if CONFIG_GREENHOUSE_HTTP_VERIFY_TLS
        .common_name = tls_common_name[0] != '\0' ? tls_common_name : NULL,
        .skip_cert_common_name_check = false,
#endif
    };

    ESP_LOGI(TAG, "Sending %s request", method == HTTP_METHOD_GET ? "GET" : "POST");
    ESP_LOGI(TAG, "Request URL: %s", url);

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        ESP_LOGE(TAG, "HTTP client initialization failed");
        error = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    error = esp_http_client_set_method(client, method);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Setting HTTP method failed: %s", esp_err_to_name(error));
        goto cleanup;
    }

    if (method == HTTP_METHOD_POST) {
        error = esp_http_client_set_header(client, "Content-Type", "application/json");
        if (error == ESP_OK) {
            error = esp_http_client_set_header(client, header_name, header_value);
        }
        if (error == ESP_OK) {
            const size_t body_length = strlen(json_body);
            if (body_length > INT_MAX) {
                error = ESP_ERR_INVALID_SIZE;
            } else {
                error = esp_http_client_set_post_field(client, json_body, (int)body_length);
            }
        }
        if (error != ESP_OK) {
            ESP_LOGE(TAG, "Configuring HTTP POST failed: %s", esp_err_to_name(error));
            goto cleanup;
        }
    }

    error = esp_http_client_perform(client);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "HTTP transport/request failed: %s (0x%x)",
                 esp_err_to_name(error), (unsigned int)error);
        goto cleanup;
    }

    const int received_status = esp_http_client_get_status_code(client);
    ESP_LOGI(TAG, "HTTP Status Code: %d", received_status);

    if (response.overflow) {
        ESP_LOGE(TAG, "Response body exceeded the %u-byte limit",
                 (unsigned int)GREENHOUSE_HTTP_RESPONSE_MAX_LENGTH);
        error = ESP_ERR_INVALID_SIZE;
        goto cleanup;
    }

    if (method == HTTP_METHOD_GET) {
        ESP_LOGI(TAG, "Response Body: %s",
                 response.length > 0 ? response.body : "<empty>");
        if (received_status < 200 || received_status >= 300) {
            ESP_LOGE(TAG, "Backend returned non-success HTTP status %d", received_status);
            error = ESP_ERR_INVALID_RESPONSE;
            goto cleanup;
        }
        ESP_LOGI(TAG, "HTTP GET completed successfully");
    } else {
        if (response.length + 1 > response_body_size) {
            ESP_LOGE(TAG, "Response body exceeds caller buffer capacity");
            error = ESP_ERR_INVALID_SIZE;
            goto cleanup;
        }
        memcpy(response_body, response.body, response.length + 1);
        *status_code = received_status;
    }

cleanup:
    if (client != NULL) {
        const esp_err_t cleanup_error = esp_http_client_cleanup(client);
        if (cleanup_error != ESP_OK) {
            ESP_LOGW(TAG, "HTTP client cleanup failed: %s", esp_err_to_name(cleanup_error));
            if (error == ESP_OK) {
                error = cleanup_error;
            }
        }
    }
    free(response.body);
    return error;
}

esp_err_t greenhouse_http_get(const char *path)
{
    return perform_request(HTTP_METHOD_GET, path, NULL, NULL, NULL,
                           NULL, NULL, 0);
}

esp_err_t greenhouse_http_post_json(const char *path,
                                     const char *json_body,
                                     const char *header_name,
                                     const char *header_value,
                                     int *status_code,
                                     char *response_body,
                                     size_t response_body_size)
{
    return perform_request(HTTP_METHOD_POST, path, json_body,
                           header_name, header_value, status_code,
                           response_body, response_body_size);
}
