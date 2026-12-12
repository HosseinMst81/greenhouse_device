#include "greenhouse_telemetry.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "greenhouse_time.h"

#define TELEMETRY_MAX_READINGS 32
#define TELEMETRY_MAX_PACKET_SIZE 16384

bool greenhouse_telemetry_record_transition(
    greenhouse_telemetry_record_state_t current,
    greenhouse_telemetry_record_event_t event,
    greenhouse_telemetry_record_state_t *next)
{
    if (next == NULL) {
        return false;
    }

    greenhouse_telemetry_record_state_t target;
    switch (event) {
    case GREENHOUSE_TELEMETRY_RECORD_EVENT_PERSISTED:
        if (current != GREENHOUSE_TELEMETRY_RECORD_CREATED) return false;
        target = GREENHOUSE_TELEMETRY_RECORD_PERSISTED;
        break;
    case GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED:
        if (current != GREENHOUSE_TELEMETRY_RECORD_PERSISTED &&
            current != GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING) return false;
        target = GREENHOUSE_TELEMETRY_RECORD_PUBLISHING;
        break;
    case GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED:
        if (current != GREENHOUSE_TELEMETRY_RECORD_PUBLISHING) return false;
        target = GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_PUBACK;
        break;
    case GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED:
        if (current != GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_PUBACK) return false;
        target = GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_BACKEND_ACK;
        break;
    case GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_FAILED:
    case GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_TIMEOUT:
    case GREENHOUSE_TELEMETRY_RECORD_EVENT_DISCONNECTED:
        if (current != GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_PUBACK &&
            current != GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_BACKEND_ACK &&
            current != GREENHOUSE_TELEMETRY_RECORD_PUBLISHING) return false;
        target = GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING;
        break;
    case GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DONE:
        if (current != GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_BACKEND_ACK) return false;
        target = GREENHOUSE_TELEMETRY_RECORD_COMPLETED;
        break;
    case GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DROP:
        if (current != GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_BACKEND_ACK) return false;
        target = GREENHOUSE_TELEMETRY_RECORD_REJECTED;
        break;
    case GREENHOUSE_TELEMETRY_RECORD_EVENT_DEAD_LETTERED:
        if (current != GREENHOUSE_TELEMETRY_RECORD_REJECTED) return false;
        target = GREENHOUSE_TELEMETRY_RECORD_DEAD_LETTER;
        break;
    default:
        return false;
    }
    *next = target;
    return true;
}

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

static bool object_has_only_keys(const cJSON *object,
                                 const char *const *allowed_keys,
                                 size_t allowed_key_count)
{
    if (!cJSON_IsObject(object)) return false;
    for (const cJSON *item = object->child; item != NULL; item = item->next) {
        if (item->string == NULL) return false;
        bool allowed = false;
        for (size_t index = 0; index < allowed_key_count; ++index) {
            if (strcmp(item->string, allowed_keys[index]) == 0) {
                allowed = true;
                break;
            }
        }
        if (!allowed) return false;
        for (const cJSON *previous = object->child; previous != item; previous = previous->next) {
            if (previous->string != NULL && strcmp(previous->string, item->string) == 0) return false;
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
                                          greenhouse_telemetry_ack_message_t *ack)
{
    if (payload == NULL || ack == NULL || payload_length == 0 || payload_length > 1024) {
        return ESP_ERR_INVALID_ARG;
    }

    char *json = malloc(payload_length + 1);
    if (json == NULL) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(json, payload, payload_length);
    json[payload_length] = '\0';

    const char *parse_end = NULL;
    cJSON *root = cJSON_ParseWithLengthOpts(json, payload_length + 1, &parse_end, 1);
    if (root == NULL || parse_end == NULL) {
        cJSON_Delete(root);
        free(json);
        return ESP_ERR_INVALID_RESPONSE;
    }
    while (*parse_end == ' ' || *parse_end == '\t' || *parse_end == '\r' ||
           *parse_end == '\n') {
        ++parse_end;
    }
    if (parse_end != json + payload_length || *parse_end != '\0' ||
        !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        free(json);
        return ESP_ERR_INVALID_RESPONSE;
    }

    const cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "version");
    const cJSON *recorded_at = cJSON_GetObjectItemCaseSensitive(root, "recordedAt");
    const cJSON *outcome = cJSON_GetObjectItemCaseSensitive(root, "outcome");
    const cJSON *reason = cJSON_GetObjectItemCaseSensitive(root, "reason");
    const cJSON *rejected = cJSON_GetObjectItemCaseSensitive(root, "rejected");
    static const char *const ack_keys[] = {"version", "recordedAt", "outcome", "reason", "rejected"};
    esp_err_t result = ESP_ERR_INVALID_RESPONSE;
    greenhouse_telemetry_ack_message_t parsed = {0};

    if (!object_has_only_keys(root, ack_keys, sizeof(ack_keys) / sizeof(ack_keys[0])) ||
        !cJSON_IsNumber(version) || version->valuedouble != 1.0 ||
        !cJSON_IsString(recorded_at) ||
        !greenhouse_time_is_valid_utc_timestamp(recorded_at->valuestring) ||
        !cJSON_IsString(outcome)) {
        goto cleanup;
    }
    if (strcmp(outcome->valuestring, "DONE") == 0) {
        parsed.outcome = GREENHOUSE_TELEMETRY_ACK_DONE;
    } else if (strcmp(outcome->valuestring, "DROP") == 0) {
        parsed.outcome = GREENHOUSE_TELEMETRY_ACK_DROP;
    } else {
        goto cleanup;
    }
    if (reason != NULL) {
        if (!cJSON_IsString(reason) || reason->valuestring == NULL ||
            strlen(reason->valuestring) >= sizeof(parsed.reason)) {
            goto cleanup;
        }
        parsed.has_reason = true;
        memcpy(parsed.reason, reason->valuestring, strlen(reason->valuestring) + 1);
    }
    if (rejected != NULL) {
        if (!cJSON_IsArray(rejected) || cJSON_GetArraySize(rejected) > TELEMETRY_MAX_READINGS) {
            goto cleanup;
        }
        parsed.has_rejected = true;
        parsed.rejected_count = cJSON_GetArraySize(rejected);
        for (int index = 0; index < parsed.rejected_count; ++index) {
            const cJSON *entry = cJSON_GetArrayItem(rejected, index);
            const cJSON *metric = cJSON_GetObjectItemCaseSensitive(entry, "metric");
            const cJSON *value = cJSON_GetObjectItemCaseSensitive(entry, "value");
            const cJSON *rejection_reason = cJSON_GetObjectItemCaseSensitive(entry, "reason");
            static const char *const rejected_keys[] = {"metric", "value", "reason"};
            if (!object_has_only_keys(entry, rejected_keys,
                                      sizeof(rejected_keys) / sizeof(rejected_keys[0])) ||
                !cJSON_IsString(metric) || !metric_id_is_valid(metric->valuestring) ||
                metric->valuestring == NULL || !cJSON_IsNumber(value) ||
                !isfinite(value->valuedouble) || !cJSON_IsString(rejection_reason) ||
                rejection_reason->valuestring == NULL ||
                strlen(rejection_reason->valuestring) >= 64) {
                goto cleanup;
            }
        }
    }
    memcpy(parsed.recorded_at, recorded_at->valuestring, sizeof(parsed.recorded_at));
    *ack = parsed;
    result = ESP_OK;

cleanup:
    cJSON_Delete(root);
    free(json);
    return result;
}

esp_err_t greenhouse_telemetry_transaction_begin(
    greenhouse_telemetry_transaction_t *transaction, const char *recorded_at)
{
    if (transaction == NULL || !greenhouse_time_is_valid_utc_timestamp(recorded_at)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (transaction->state == GREENHOUSE_TELEMETRY_WAITING_FOR_ACK) {
        return ESP_ERR_INVALID_STATE;
    }
    memcpy(transaction->recorded_at, recorded_at, sizeof(transaction->recorded_at));
    transaction->state = GREENHOUSE_TELEMETRY_WAITING_FOR_ACK;
    return ESP_OK;
}

bool greenhouse_telemetry_transaction_accept_ack(
    greenhouse_telemetry_transaction_t *transaction,
    const greenhouse_telemetry_ack_message_t *ack)
{
    if (transaction == NULL || ack == NULL ||
        transaction->state != GREENHOUSE_TELEMETRY_WAITING_FOR_ACK ||
        (ack->outcome != GREENHOUSE_TELEMETRY_ACK_DONE &&
         ack->outcome != GREENHOUSE_TELEMETRY_ACK_DROP) ||
        !greenhouse_time_is_valid_utc_timestamp(ack->recorded_at) ||
        strcmp(transaction->recorded_at, ack->recorded_at) != 0) {
        return false;
    }
    transaction->state = ack->outcome == GREENHOUSE_TELEMETRY_ACK_DONE
                             ? GREENHOUSE_TELEMETRY_ACK_COMPLETED_DONE
                             : GREENHOUSE_TELEMETRY_ACK_COMPLETED_DROP;
    return true;
}

bool greenhouse_telemetry_transaction_end(
    greenhouse_telemetry_transaction_t *transaction,
    greenhouse_telemetry_transaction_state_t terminal_state)
{
    if (transaction == NULL || transaction->state != GREENHOUSE_TELEMETRY_WAITING_FOR_ACK ||
        (terminal_state != GREENHOUSE_TELEMETRY_ACK_TIMED_OUT &&
         terminal_state != GREENHOUSE_TELEMETRY_ACK_DISCONNECTED &&
         terminal_state != GREENHOUSE_TELEMETRY_ACK_ABORTED)) {
        return false;
    }
    transaction->state = terminal_state;
    return true;
}
