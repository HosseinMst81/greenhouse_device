#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "greenhouse_telemetry.h"

#define GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS 300
#define GREENHOUSE_TELEMETRY_QUEUE_MAX_PACKET_SIZE 16384
#define GREENHOUSE_TELEMETRY_QUEUE_REASON_SIZE 101
#define GREENHOUSE_TELEMETRY_QUEUE_DIAGNOSTIC_SIZE 8193
#define GREENHOUSE_TELEMETRY_TTL_MILLISECONDS UINT64_C(86400000)

typedef struct {
    void *context;
    size_t size;
    size_t sector_size;
    esp_err_t (*read)(void *context, size_t offset, void *data, size_t length);
    esp_err_t (*write)(void *context, size_t offset, const void *data, size_t length);
    esp_err_t (*erase)(void *context, size_t offset, size_t length);
} greenhouse_telemetry_journal_io_t;

typedef struct {
    uint64_t record_id;
    char message_id[37];
    char recorded_at[25];
    uint64_t expires_at;
    uint32_t payload_length;
    greenhouse_telemetry_record_state_t state;
    uint8_t retry_count;
    char rejection_reason[GREENHOUSE_TELEMETRY_QUEUE_REASON_SIZE];
    uint32_t rejection_diagnostic_offset;
    uint16_t rejection_diagnostic_length;
} greenhouse_telemetry_queue_record_t;

typedef struct {
    greenhouse_telemetry_journal_io_t io;
    greenhouse_telemetry_queue_record_t records[GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS];
    size_t record_count;
    size_t bank_size;
    size_t append_offset;
    size_t active_bank;
    size_t sector_size;
    uint64_t generation;
    uint64_t next_record_id;
    uint64_t next_event_id;
    char last_recorded_at[25];
    bool initialized;
    bool recovered_torn_tail;
    bool recovered_state_history_gap;
    uint32_t recovered_corrupt_events;
} greenhouse_telemetry_journal_t;

typedef struct {
    size_t pending_count;
    size_t completed_count;
    size_t expired_count;
    size_t dropped_count;
    size_t free_bytes;
    size_t capacity_bytes;
    bool recovered_torn_tail;
    uint32_t recovered_corrupt_events;
} greenhouse_telemetry_queue_stats_t;

esp_err_t greenhouse_telemetry_journal_init(
    greenhouse_telemetry_journal_t *journal,
    const greenhouse_telemetry_journal_io_t *io);
esp_err_t greenhouse_telemetry_journal_enqueue(
    greenhouse_telemetry_journal_t *journal,
    const char *message_id,
    const char *recorded_at,
    const char *payload,
    size_t payload_length,
    uint64_t *record_id);
esp_err_t greenhouse_telemetry_journal_read_payload(
    greenhouse_telemetry_journal_t *journal,
    uint64_t record_id,
    char *payload,
    size_t payload_capacity,
    size_t *payload_length);
esp_err_t greenhouse_telemetry_journal_transition(
    greenhouse_telemetry_journal_t *journal,
    uint64_t record_id,
    greenhouse_telemetry_record_event_t event,
    const char *reason);
esp_err_t greenhouse_telemetry_journal_transition_with_diagnostic(
    greenhouse_telemetry_journal_t *journal,
    uint64_t record_id,
    greenhouse_telemetry_record_event_t event,
    const char *reason,
    const char *diagnostic);
esp_err_t greenhouse_telemetry_journal_expire(
    greenhouse_telemetry_journal_t *journal,
    uint64_t now_utc_milliseconds,
    size_t *expired_count);
esp_err_t greenhouse_telemetry_journal_read_diagnostic(
    greenhouse_telemetry_journal_t *journal,
    uint64_t record_id,
    char *diagnostic,
    size_t diagnostic_capacity,
    size_t *diagnostic_length);
esp_err_t greenhouse_telemetry_journal_next_pending(
    const greenhouse_telemetry_journal_t *journal,
    greenhouse_telemetry_queue_record_t *record);
esp_err_t greenhouse_telemetry_journal_list_records(
    const greenhouse_telemetry_journal_t *journal,
    greenhouse_telemetry_queue_record_t *records,
    size_t capacity,
    size_t *record_count);
esp_err_t greenhouse_telemetry_journal_stats(
    const greenhouse_telemetry_journal_t *journal,
    greenhouse_telemetry_queue_stats_t *stats);

