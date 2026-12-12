#include "greenhouse_telemetry.h"

#include <math.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_random.h"
#include "greenhouse_time.h"

#define TELEMETRY_MAX_READINGS 32
#define TELEMETRY_MAX_PACKET_SIZE 16384

bool greenhouse_telemetry_message_id_is_valid(const char *message_id)
{
    if (message_id == NULL || strnlen(message_id, 37) != 36) return false;
    for (size_t index = 0; index < 36; ++index) {
        if (index == 8 || index == 13 || index == 18 || index == 23) {
            if (message_id[index] != '-') return false;
            continue;
        }
        const char c = message_id[index];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return message_id[14] == '4' &&
           (message_id[19] == '8' || message_id[19] == '9' ||
            message_id[19] == 'a' || message_id[19] == 'b');
}

esp_err_t greenhouse_telemetry_generate_message_id(char message_id[37])
{
    if (message_id == NULL) return ESP_ERR_INVALID_ARG;
    uint8_t bytes[16];
    for (size_t index = 0; index < sizeof(bytes); index += sizeof(uint32_t)) {
        const uint32_t random = esp_random();
        memcpy(bytes + index, &random, sizeof(random));
    }
    bytes[6] = (uint8_t)((bytes[6] & 0x0fU) | 0x40U);
    bytes[8] = (uint8_t)((bytes[8] & 0x3fU) | 0x80U);
    snprintf(message_id, 37,
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7],
             bytes[8], bytes[9], bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
    return ESP_OK;
}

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
        target = GREENHOUSE_TELEMETRY_RECORD_DROPPED;
        break;
    case GREENHOUSE_TELEMETRY_RECORD_EVENT_EXPIRED:
        if (current != GREENHOUSE_TELEMETRY_RECORD_PERSISTED &&
            current != GREENHOUSE_TELEMETRY_RECORD_RETRY_PENDING &&
            current != GREENHOUSE_TELEMETRY_RECORD_PUBLISHING &&
            current != GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_PUBACK &&
            current != GREENHOUSE_TELEMETRY_RECORD_WAITING_FOR_BACKEND_ACK) return false;
        target = GREENHOUSE_TELEMETRY_RECORD_EXPIRED;
        break;
    default:
        return false;
    }
    *next = target;
    return true;
}

static bool metric_name_is_valid(const char *metric)
{
    if (metric == NULL) return false;
    const size_t length = strnlen(metric, 101);
    if (length == 0 || length > 100) return false;
    for (size_t index = 0; index < length; ++index) {
        if (!isspace((unsigned char)metric[index])) return true;
    }
    return false;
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
    const char *message_id, const char *recorded_at,
    const greenhouse_telemetry_reading_t *readings,
    size_t reading_count, char *payload, size_t payload_size,
    size_t *serialized_size)
{
    if (!greenhouse_telemetry_message_id_is_valid(message_id) ||
        !greenhouse_time_is_valid_utc_timestamp(recorded_at) || readings == NULL ||
        reading_count == 0 || reading_count > TELEMETRY_MAX_READINGS ||
        payload == NULL || payload_size == 0 || serialized_size == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    cJSON *root = cJSON_CreateObject();
    cJSON *reading_array = cJSON_CreateArray();
    if (root == NULL || reading_array == NULL) {
        cJSON_Delete(root);
        cJSON_Delete(reading_array);
        return ESP_ERR_NO_MEM;
    }
    if (cJSON_AddNumberToObject(root, "version", 2) == NULL ||
        cJSON_AddStringToObject(root, "messageId", message_id) == NULL ||
        cJSON_AddStringToObject(root, "recordedAt", recorded_at) == NULL ||
        !cJSON_AddItemToObject(root, "readings", reading_array)) {
        cJSON_Delete(reading_array);
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    for (size_t index = 0; index < reading_count; ++index) {
        if (!metric_name_is_valid(readings[index].metric) || !isfinite(readings[index].value)) {
            cJSON_Delete(root);
            return ESP_ERR_INVALID_ARG;
        }
        for (size_t previous = 0; previous < index; ++previous) {
            if (strcmp(readings[index].metric, readings[previous].metric) == 0) {
                cJSON_Delete(root);
                return ESP_ERR_INVALID_ARG;
            }
        }
        cJSON *reading = cJSON_CreateObject();
        if (reading == NULL || !cJSON_AddStringToObject(reading, "metric", readings[index].metric) ||
            !cJSON_AddNumberToObject(reading, "value", readings[index].value)) {
            cJSON_Delete(reading);
            cJSON_Delete(root);
            return ESP_ERR_NO_MEM;
        }
        if (!cJSON_AddItemToArray(reading_array, reading)) {
            cJSON_Delete(reading);
            cJSON_Delete(root);
            return ESP_ERR_NO_MEM;
        }
    }
    char *serialized = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (serialized == NULL) return ESP_ERR_NO_MEM;
    const size_t used = strlen(serialized);
    if (used > TELEMETRY_MAX_PACKET_SIZE || used + 1U > payload_size) {
        cJSON_free(serialized);
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(payload, serialized, used + 1U);
    cJSON_free(serialized);
    *serialized_size = used;
    return ESP_OK;
}

esp_err_t greenhouse_telemetry_parse_ack(const char *payload, size_t payload_length,
                                          greenhouse_telemetry_ack_message_t *ack)
{
    if (payload == NULL || ack == NULL || payload_length == 0 || payload_length > 8192) {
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
    const cJSON *message_id = cJSON_GetObjectItemCaseSensitive(root, "messageId");
    const cJSON *recorded_at = cJSON_GetObjectItemCaseSensitive(root, "recordedAt");
    const cJSON *outcome = cJSON_GetObjectItemCaseSensitive(root, "outcome");
    const cJSON *reason = cJSON_GetObjectItemCaseSensitive(root, "reason");
    const cJSON *rejected = cJSON_GetObjectItemCaseSensitive(root, "rejected");
    static const char *const ack_keys[] = {"version", "messageId", "recordedAt", "outcome", "reason", "rejected"};
    esp_err_t result = ESP_ERR_INVALID_RESPONSE;
    greenhouse_telemetry_ack_message_t parsed = {0};

    if (!object_has_only_keys(root, ack_keys, sizeof(ack_keys) / sizeof(ack_keys[0])) ||
        !cJSON_IsNumber(version) || version->valuedouble != 2.0 ||
        !cJSON_IsString(message_id) || !greenhouse_telemetry_message_id_is_valid(message_id->valuestring) ||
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
            reason->valuestring[0] == '\0' ||
            strlen(reason->valuestring) > 100 || strlen(reason->valuestring) >= sizeof(parsed.reason)) {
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
                !cJSON_IsString(metric) || !metric_name_is_valid(metric->valuestring) ||
                metric->valuestring == NULL || !cJSON_IsNumber(value) ||
                !isfinite(value->valuedouble) || !cJSON_IsString(rejection_reason) ||
                rejection_reason->valuestring == NULL ||
                strlen(rejection_reason->valuestring) > 100 ||
                (strcmp(rejection_reason->valuestring, "UNKNOWN_METRIC") != 0 &&
                 strcmp(rejection_reason->valuestring, "OUT_OF_RANGE") != 0 &&
                 strcmp(rejection_reason->valuestring, "INVALID_VALUE") != 0)) {
                goto cleanup;
            }
        }
    }
    memcpy(parsed.message_id, message_id->valuestring, sizeof(parsed.message_id));
    memcpy(parsed.recorded_at, recorded_at->valuestring, sizeof(parsed.recorded_at));
    *ack = parsed;
    result = ESP_OK;

cleanup:
    cJSON_Delete(root);
    free(json);
    return result;
}

esp_err_t greenhouse_telemetry_transaction_begin(
    greenhouse_telemetry_transaction_t *transaction, const char *message_id,
    const char *recorded_at)
{
    if (transaction == NULL || !greenhouse_telemetry_message_id_is_valid(message_id) ||
        !greenhouse_time_is_valid_utc_timestamp(recorded_at)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (transaction->state == GREENHOUSE_TELEMETRY_WAITING_FOR_ACK) {
        return ESP_ERR_INVALID_STATE;
    }
    memcpy(transaction->message_id, message_id, sizeof(transaction->message_id));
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
        !greenhouse_telemetry_message_id_is_valid(ack->message_id) ||
        strcmp(transaction->message_id, ack->message_id) != 0) {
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
