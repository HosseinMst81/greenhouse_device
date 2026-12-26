#pragma once

#include <stdbool.h>

#define GREENHOUSE_TELEMETRY_ACK_GATE_MESSAGE_ID_SIZE 37

typedef struct {
    char active_message_id[GREENHOUSE_TELEMETRY_ACK_GATE_MESSAGE_ID_SIZE];
    bool ack_enqueued;
} greenhouse_telemetry_ack_gate_t;

/* The caller serializes access when using this gate from multiple tasks. */
void greenhouse_telemetry_ack_gate_set_active(
    greenhouse_telemetry_ack_gate_t *gate,
    const char *message_id);

bool greenhouse_telemetry_ack_gate_try_reserve(
    greenhouse_telemetry_ack_gate_t *gate,
    const char *message_id);

void greenhouse_telemetry_ack_gate_release(
    greenhouse_telemetry_ack_gate_t *gate,
    const char *message_id);

void greenhouse_telemetry_ack_gate_clear(
    greenhouse_telemetry_ack_gate_t *gate,
    const char *message_id);
