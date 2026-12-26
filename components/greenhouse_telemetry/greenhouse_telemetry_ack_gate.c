#include "greenhouse_telemetry_ack_gate.h"

#include <string.h>

void greenhouse_telemetry_ack_gate_set_active(
    greenhouse_telemetry_ack_gate_t *gate,
    const char *message_id)
{
    if (gate == NULL || message_id == NULL ||
        strnlen(message_id, GREENHOUSE_TELEMETRY_ACK_GATE_MESSAGE_ID_SIZE) !=
            GREENHOUSE_TELEMETRY_ACK_GATE_MESSAGE_ID_SIZE - 1U) {
        return;
    }
    if (strcmp(gate->active_message_id, message_id) == 0) return;
    memcpy(gate->active_message_id, message_id, GREENHOUSE_TELEMETRY_ACK_GATE_MESSAGE_ID_SIZE);
    gate->ack_enqueued = false;
}

bool greenhouse_telemetry_ack_gate_try_reserve(
    greenhouse_telemetry_ack_gate_t *gate,
    const char *message_id)
{
    if (gate == NULL || message_id == NULL || gate->active_message_id[0] == '\0' ||
        strcmp(gate->active_message_id, message_id) != 0 || gate->ack_enqueued) {
        return false;
    }
    gate->ack_enqueued = true;
    return true;
}

void greenhouse_telemetry_ack_gate_release(
    greenhouse_telemetry_ack_gate_t *gate,
    const char *message_id)
{
    if (gate != NULL && message_id != NULL &&
        strcmp(gate->active_message_id, message_id) == 0) {
        gate->ack_enqueued = false;
    }
}

void greenhouse_telemetry_ack_gate_clear(
    greenhouse_telemetry_ack_gate_t *gate,
    const char *message_id)
{
    if (gate != NULL && message_id != NULL &&
        strcmp(gate->active_message_id, message_id) == 0) {
        gate->active_message_id[0] = '\0';
        gate->ack_enqueued = false;
    }
}
