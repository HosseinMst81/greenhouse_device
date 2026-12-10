#include "greenhouse_telemetry.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "greenhouse_http.h"

#define GREENHOUSE_TELEMETRY_ENDPOINT "/api/v1/measurements"
#define GREENHOUSE_TELEMETRY_RESPONSE_SIZE 1024
#define GREENHOUSE_TELEMETRY_PAYLOAD_SIZE 256

static const char *TAG = "GREENHOUSE_TELEMETRY";

typedef struct {
    const char *metric;
    const char *unit;
    double minimum;
    double maximum;
    double value;
} greenhouse_measurement_t;

static const greenhouse_measurement_t test_measurements[] = {
    {"temp_ambient_1", "celsius", -40.0, 80.0, 24.5},
    {"humidity_ambient_1", "percent", 0.0, 100.0, 90.0},
    {"co2_level", "ppm", 0.0, 10000.0, 1200.0},
};

static bool measurement_is_valid(const greenhouse_measurement_t *measurement)
{
    if (measurement == NULL || measurement->metric == NULL || measurement->unit == NULL ||
        measurement->value < measurement->minimum ||
        measurement->value > measurement->maximum) {
        return false;
    }

    if (strcmp(measurement->metric, "temp_ambient_1") == 0) {
        return strcmp(measurement->unit, "celsius") == 0 &&
               measurement->minimum == -40.0 && measurement->maximum == 80.0;
    }
    if (strcmp(measurement->metric, "humidity_ambient_1") == 0) {
        return strcmp(measurement->unit, "percent") == 0 &&
               measurement->minimum == 0.0 && measurement->maximum == 100.0;
    }
    if (strcmp(measurement->metric, "co2_level") == 0) {
        return strcmp(measurement->unit, "ppm") == 0 &&
               measurement->minimum == 0.0 && measurement->maximum == 10000.0;
    }
    return false;
}

static esp_err_t create_recorded_at(char *timestamp, size_t timestamp_size)
{
    const time_t now = time(NULL);
    /* Reject unset clocks rather than fabricating a timestamp. */
    if (now < 1577836800) { /* 2020-01-01T00:00:00Z */
        ESP_LOGE(TAG, "System clock is not synchronized to a valid UTC time");
        return ESP_ERR_INVALID_STATE;
    }

    struct tm utc_time;
    if (gmtime_r(&now, &utc_time) == NULL ||
        strftime(timestamp, timestamp_size, "%Y-%m-%dT%H:%M:%S.000Z", &utc_time) == 0) {
        ESP_LOGE(TAG, "Unable to format UTC timestamp");
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

static esp_err_t submit_measurement(const greenhouse_measurement_t *measurement)
{
    if (!measurement_is_valid(measurement)) {
        ESP_LOGE(TAG, "Metric definition or test value failed local validation");
        return ESP_ERR_INVALID_ARG;
    }

    char recorded_at[32];
    esp_err_t error = create_recorded_at(recorded_at, sizeof(recorded_at));
    if (error != ESP_OK) {
        return error;
    }

    char payload[GREENHOUSE_TELEMETRY_PAYLOAD_SIZE];
    const int payload_length = snprintf(payload, sizeof(payload),
                                        "{\"metric\":\"%s\",\"value\":%.1f,\"recordedAt\":\"%s\"}",
                                        measurement->metric, measurement->value,
                                        recorded_at);
    if (payload_length < 0 || (size_t)payload_length >= sizeof(payload)) {
        ESP_LOGE(TAG, "JSON payload exceeds the supported size for %s", measurement->metric);
        return ESP_ERR_INVALID_SIZE;
    }

    char response[GREENHOUSE_TELEMETRY_RESPONSE_SIZE] = {0};
    int status_code = 0;
    error = greenhouse_http_post_json(GREENHOUSE_TELEMETRY_ENDPOINT,
                                      payload,
                                      "X-API-Key",
                                      CONFIG_GREENHOUSE_TELEMETRY_API_KEY,
                                      &status_code,
                                      response,
                                      sizeof(response));
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Submission failed for %s: %s (0x%x)",
                 measurement->metric, esp_err_to_name(error), (unsigned int)error);
        return error;
    }

    ESP_LOGI(TAG, "Metric: %s (%s), value: %.1f, recordedAt: %s",
             measurement->metric, measurement->unit, measurement->value, recorded_at);
    const char *safe_response = response;
    if (strstr(response, CONFIG_GREENHOUSE_TELEMETRY_API_KEY) != NULL) {
        safe_response = "<redacted: response contained the configured API key>";
    }
    ESP_LOGI(TAG, "Response body for %s: %s",
             measurement->metric, safe_response[0] != '\0' ? safe_response : "<empty>");

    if (status_code == 202) {
        ESP_LOGI(TAG, "Measurement accepted for processing: %s (HTTP 202)",
                 measurement->metric);
        return ESP_OK;
    }
    if (status_code >= 200 && status_code < 300) {
        ESP_LOGW(TAG, "Measurement returned successful HTTP status %d (expected 202): %s",
                 status_code, measurement->metric);
        return ESP_OK;
    }
    if (status_code == 400) {
        ESP_LOGE(TAG, "Backend rejected measurement payload: %s (HTTP 400)",
                 measurement->metric);
    } else if (status_code == 401 || status_code == 403) {
        ESP_LOGE(TAG, "Authentication/authorization failed for %s (HTTP %d)",
                 measurement->metric, status_code);
    } else if (status_code == 429) {
        ESP_LOGE(TAG, "Backend rate-limited %s (HTTP 429)", measurement->metric);
    } else if (status_code >= 500 && status_code <= 599) {
        ESP_LOGE(TAG, "Backend server failure for %s (HTTP %d)",
                 measurement->metric, status_code);
    } else {
        ESP_LOGE(TAG, "Unexpected HTTP status for %s: %d",
                 measurement->metric, status_code);
    }
    return ESP_ERR_INVALID_RESPONSE;
}

esp_err_t greenhouse_telemetry_send_test_measurements(void)
{
    const size_t api_key_length = strlen(CONFIG_GREENHOUSE_TELEMETRY_API_KEY);
    if (api_key_length == 0 || api_key_length > 256) {
        ESP_LOGE(TAG, "Device API key is missing or exceeds the 256-byte limit");
        return ESP_ERR_INVALID_STATE;
    }

    size_t accepted_count = 0;
    size_t failed_count = 0;
    const size_t measurement_count = sizeof(test_measurements) / sizeof(test_measurements[0]);

    for (size_t index = 0; index < measurement_count; ++index) {
        const esp_err_t error = submit_measurement(&test_measurements[index]);
        if (error == ESP_OK) {
            ++accepted_count;
        } else {
            ++failed_count;
        }
    }

    ESP_LOGI(TAG, "Telemetry test completed: %u accepted, %u failed",
             (unsigned int)accepted_count, (unsigned int)failed_count);
    return failed_count == 0 ? ESP_OK : ESP_FAIL;
}
