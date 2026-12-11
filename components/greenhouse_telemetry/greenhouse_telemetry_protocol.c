#include "greenhouse_telemetry.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "greenhouse_time.h"

#define TELEMETRY_MAX_READINGS 32
#define TELEMETRY_MAX_PACKET_SIZE 16384

static bool metric_id_is_valid(const char *metric)
{
    if (metric == NULL) {
        return false;
    }
    const size_t length = strlen(metric);
    if (length == 0 || length > 64 || metric[0] < 'a' || metric[0] > 'z') {
        return false;
    }
    for (size_t index = 1; index < length; ++index) {
        const char character = metric[index];
        if (!((character >= 'a' && character <= 'z') ||
              (character >= '0' && character <= '9') || character == '_')) {
            return false;
        }
    }
    return true;
}

esp_err_t greenhouse_telemetry_build_batch_packet(
    const char *recorded_at, const greenhouse_telemetry_reading_t *readings,
    size_t reading_count, char *payload, size_t payload_size,
    size_t *serialized_size)
{
    if (!greenhouse_time_is_valid_utc_timestamp(recorded_at) || readings == NULL ||
        reading_count == 0 || reading_count > TELEMETRY_MAX_READINGS ||
        payload == NULL || payload_size == 0 || serialized_size == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t used = 0;
    int written = snprintf(payload, payload_size,
                           "{\"version\":1,\"recordedAt\":\"%s\",\"readings\":[",
                           recorded_at);
    if (written < 0 || (size_t)written >= payload_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    used = (size_t)written;

    for (size_t index = 0; index < reading_count; ++index) {
        if (!metric_id_is_valid(readings[index].metric) || !isfinite(readings[index].value)) {
            return ESP_ERR_INVALID_ARG;
        }
        for (size_t previous = 0; previous < index; ++previous) {
            if (strcmp(readings[index].metric, readings[previous].metric) == 0) {
                return ESP_ERR_INVALID_ARG;
            }
        }
        written = snprintf(payload + used, payload_size - used,
                           "%s{\"metric\":\"%s\",\"value\":%.9g}",
                           index == 0 ? "" : ",", readings[index].metric,
                           readings[index].value);
        if (written < 0 || (size_t)written >= payload_size - used) {
            return ESP_ERR_INVALID_SIZE;
        }
        used += (size_t)written;
    }

    written = snprintf(payload + used, payload_size - used, "]}");
    if (written < 0 || (size_t)written >= payload_size - used) {
        return ESP_ERR_INVALID_SIZE;
    }
    used += (size_t)written;
    if (used > TELEMETRY_MAX_PACKET_SIZE) {
        return ESP_ERR_INVALID_SIZE;
    }
    *serialized_size = used;
    return ESP_OK;
}

esp_err_t greenhouse_telemetry_parse_ack(const char *payload, size_t payload_length,
                                          greenhouse_telemetry_ack_t *outcome)
{
    if (payload == NULL || outcome == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (payload_length == 4 && memcmp(payload, "DONE", 4) == 0) {
        *outcome = GREENHOUSE_TELEMETRY_ACK_DONE;
        return ESP_OK;
    }
    if (payload_length == 4 && memcmp(payload, "DROP", 4) == 0) {
        *outcome = GREENHOUSE_TELEMETRY_ACK_DROP;
        return ESP_OK;
    }
    return ESP_ERR_INVALID_RESPONSE;
}
