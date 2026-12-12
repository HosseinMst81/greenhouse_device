#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "greenhouse_telemetry_journal.h"

esp_err_t greenhouse_telemetry_queue_init(void);
esp_err_t greenhouse_telemetry_queue_enqueue(
    const char *message_id,
    const char *recorded_at,
    const char *payload,
    size_t payload_length,
    uint64_t *record_id);
esp_err_t greenhouse_telemetry_queue_read_payload(
    uint64_t record_id,
    char *payload,
    size_t payload_capacity,
    size_t *payload_length);
esp_err_t greenhouse_telemetry_queue_transition(
    uint64_t record_id,
    greenhouse_telemetry_record_event_t event,
    const char *reason);
esp_err_t greenhouse_telemetry_queue_transition_with_diagnostic(
    uint64_t record_id,
    greenhouse_telemetry_record_event_t event,
    const char *reason,
    const char *diagnostic);
esp_err_t greenhouse_telemetry_queue_read_diagnostic(
    uint64_t record_id,
    char *diagnostic,
    size_t diagnostic_capacity,
    size_t *diagnostic_length);
esp_err_t greenhouse_telemetry_queue_next_pending(
    greenhouse_telemetry_queue_record_t *record);
esp_err_t greenhouse_telemetry_queue_list_records(
    greenhouse_telemetry_queue_record_t *records,
    size_t capacity,
    size_t *record_count);
esp_err_t greenhouse_telemetry_queue_stats(greenhouse_telemetry_queue_stats_t *stats);
esp_err_t greenhouse_telemetry_queue_expire(uint64_t now_utc_milliseconds, size_t *expired_count);

