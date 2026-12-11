#pragma once

#include <stddef.h>

#include "esp_err.h"

typedef struct {
    const char *metric;
    double value;
} greenhouse_telemetry_reading_t;

typedef enum {
    GREENHOUSE_TELEMETRY_ACK_DONE,
    GREENHOUSE_TELEMETRY_ACK_DROP,
} greenhouse_telemetry_ack_t;

/** Validate and serialize one version-1 batch packet. */
esp_err_t greenhouse_telemetry_build_batch_packet(
    const char *recorded_at, const greenhouse_telemetry_reading_t *readings,
    size_t reading_count, char *payload, size_t payload_size,
    size_t *serialized_size);

/** Parse the terminal ACK token DONE or DROP. */
esp_err_t greenhouse_telemetry_parse_ack(const char *payload, size_t payload_length,
                                          greenhouse_telemetry_ack_t *outcome);

/** Publish the configured three-reading test batch and await terminal Backend ACK. */
esp_err_t greenhouse_telemetry_send_test_batch(void);
