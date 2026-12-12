#pragma once

#include <stddef.h>
#include <stdbool.h>

#include "esp_err.h"

typedef struct {
    const char *metric;
    double value;
} greenhouse_telemetry_reading_t;

typedef enum {
    GREENHOUSE_TELEMETRY_ACK_DONE,
    GREENHOUSE_TELEMETRY_ACK_DROP,
} greenhouse_telemetry_ack_t;

typedef struct {
    greenhouse_telemetry_ack_t outcome;
    char recorded_at[25];
    bool has_reason;
    char reason[64];
    bool has_rejected;
    int rejected_count;
} greenhouse_telemetry_ack_message_t;

typedef enum {
    GREENHOUSE_TELEMETRY_TRANSACTION_IDLE,
    GREENHOUSE_TELEMETRY_WAITING_FOR_ACK,
    GREENHOUSE_TELEMETRY_ACK_COMPLETED_DONE,
    GREENHOUSE_TELEMETRY_ACK_COMPLETED_DROP,
    GREENHOUSE_TELEMETRY_ACK_TIMED_OUT,
    GREENHOUSE_TELEMETRY_ACK_DISCONNECTED,
    GREENHOUSE_TELEMETRY_ACK_ABORTED,
} greenhouse_telemetry_transaction_state_t;

/** Durable per-record lifecycle. Transport PUBACK is never a terminal state. */
typedef enum {
    GREENHOUSE_TELEMETRY_RECORD_CREATED,
    GREENHOUSE_TELEMETRY_RECORD_PERSISTED,
    GREENHOUSE_TELEMETRY_RECORD_PUBLISHING,
    GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_PUBACK,
    GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_BACKEND_ACK,
    GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING,
    GREENHOUSE_TELEMETRY_RECORD_COMPLETED,
    GREENHOUSE_TELEMETRY_RECORD_REJECTED,
    GREENHOUSE_TELEMETRY_RECORD_DEAD_LETTER,
} greenhouse_telemetry_record_state_t;

typedef enum {
    GREENHOUSE_TELEMETRY_RECORD_EVENT_PERSISTED,
    GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED,
    GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED,
    GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED,
    GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_FAILED,
    GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_TIMEOUT,
    GREENHOUSE_TELEMETRY_RECORD_EVENT_DISCONNECTED,
    GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DONE,
    GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DROP,
    GREENHOUSE_TELEMETRY_RECORD_EVENT_DEAD_LETTERED,
} greenhouse_telemetry_record_event_t;

/** Validate one lifecycle transition; callers persist the returned state before acting on it. */
bool greenhouse_telemetry_record_transition(
    greenhouse_telemetry_record_state_t current,
    greenhouse_telemetry_record_event_t event,
    greenhouse_telemetry_record_state_t *next);

typedef struct {
    char recorded_at[25];
    greenhouse_telemetry_transaction_state_t state;
} greenhouse_telemetry_transaction_t;

/** Validate and serialize one version-1 batch packet. */
esp_err_t greenhouse_telemetry_build_batch_packet(
    const char *recorded_at, const greenhouse_telemetry_reading_t *readings,
    size_t reading_count, char *payload, size_t payload_size,
    size_t *serialized_size);

/** Parse and validate the version-1 JSON terminal ACK. */
esp_err_t greenhouse_telemetry_parse_ack(const char *payload, size_t payload_length,
                                          greenhouse_telemetry_ack_message_t *ack);

/** Start the single in-flight packet transaction using its recordedAt identity. */
esp_err_t greenhouse_telemetry_transaction_begin(
    greenhouse_telemetry_transaction_t *transaction, const char *recorded_at);

/** Accept only the first terminal ACK whose recordedAt matches the packet. */
bool greenhouse_telemetry_transaction_accept_ack(
    greenhouse_telemetry_transaction_t *transaction,
    const greenhouse_telemetry_ack_message_t *ack);

/** End a waiting transaction after timeout or transport disconnect. */
bool greenhouse_telemetry_transaction_end(
    greenhouse_telemetry_transaction_t *transaction,
    greenhouse_telemetry_transaction_state_t terminal_state);

/** Initialize persistent queue, subscribe to ACK topic and start continuous delivery. */
esp_err_t greenhouse_telemetry_prepare(void);

/** Start the continuous delivery task and its bounded MQTT ACK handoff. */
esp_err_t greenhouse_telemetry_start(void);

/** Persist a caller-provided batch for asynchronous reliable delivery. */
esp_err_t greenhouse_telemetry_submit_batch(
    const char *recorded_at, const greenhouse_telemetry_reading_t *readings,
    size_t reading_count);

/** Persist the configured simulated three-reading demo batch. */
esp_err_t greenhouse_telemetry_send_test_batch(void);
