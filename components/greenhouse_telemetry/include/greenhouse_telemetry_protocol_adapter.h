#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"
#include "greenhouse_telemetry.h"

/* Opaque queue-owned identity. The protocol adapter cannot assume its shape. */
typedef struct greenhouse_telemetry_record_handle greenhouse_telemetry_record_handle_t;

typedef struct {
    greenhouse_telemetry_ack_message_t terminal;
} greenhouse_telemetry_protocol_ack_t;

/* The durable queue owns packet bytes and local record identity. A protocol
 * adapter alone owns the wire schema, version, topic rules and ACK correlation.
 * No adapter is installed until the cross-repository contract is approved. */
typedef struct {
    esp_err_t (*encode_packet)(
        const greenhouse_telemetry_record_handle_t *record,
        const char *recorded_at,
        const greenhouse_telemetry_reading_t *readings,
        size_t reading_count,
        char *payload,
        size_t payload_capacity,
        size_t *payload_length);
    esp_err_t (*parse_ack)(
        const char *topic,
        const char *payload,
        size_t payload_length,
        greenhouse_telemetry_protocol_ack_t *ack);
    bool (*ack_matches)(
        const greenhouse_telemetry_record_handle_t *record,
        const char *topic,
        const char *payload,
        size_t payload_length);
} greenhouse_telemetry_protocol_adapter_t;
