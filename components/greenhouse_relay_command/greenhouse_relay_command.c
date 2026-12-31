#include "greenhouse_relay_command.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "greenhouse_mqtt.h"
#include "greenhouse_http.h"
#include "greenhouse_relay.h"
#include "greenhouse_time.h"
#include "nvs.h"

#define COMMAND_QUEUE_DEPTH 4
#define COMMAND_TOPIC_MAX 128
#define COMMAND_PAYLOAD_MAX 1024
#define COMMAND_CONNECTED_BIT BIT0
#define COMMAND_JOURNAL_MAGIC 0x524c5931U
#define COMMAND_JOURNAL_VERSION 1U
#define COMMAND_JOURNAL_ENTRIES 16

static const char *TAG = "GREENHOUSE_RELAY_CMD";
static bool s_report_started;
#if CONFIG_GREENHOUSE_RELAY_REMOTE_COMMANDS_ENABLE
static QueueHandle_t s_command_queue;
static EventGroupHandle_t s_connection_events;
static bool s_started;
static volatile bool s_subscribed;
static uint32_t s_connection_generation;
static portMUX_TYPE s_connection_mux = portMUX_INITIALIZER_UNLOCKED;

typedef struct {
    size_t payload_length;
    char topic[COMMAND_TOPIC_MAX];
    char payload[COMMAND_PAYLOAD_MAX + 1];
} command_envelope_t;

typedef struct {
    uint8_t valid;
    char command_id[37];
    char operation[4];
    char status[12];
    char reported_state[4];
} command_journal_entry_t;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t next_index;
    command_journal_entry_t entries[COMMAND_JOURNAL_ENTRIES];
} command_journal_t;

typedef struct {
    char command_id[37];
    char operation[4];
    char issued_at[25];
    char expires_at[25];
    uint64_t issued_ms;
    uint64_t expires_ms;
} parsed_command_t;
#endif

static esp_err_t report_firmware_capabilities(void)
{
    const esp_app_desc_t *app = esp_app_get_description();
    greenhouse_relay_state_t relay_state = GREENHOUSE_RELAY_OFF;
    const esp_err_t state_error = greenhouse_relay_get_state(
        GREENHOUSE_RELAY_CHANNEL_1, &relay_state);
#if CONFIG_GREENHOUSE_RELAY_REMOTE_COMMANDS_ENABLE
    const bool remote_enabled = state_error == ESP_OK;
#else
    const bool remote_enabled = false;
#endif

    cJSON *root = cJSON_CreateObject();
    cJSON *capabilities = cJSON_CreateArray();
    cJSON *relay = cJSON_CreateObject();
    if (root == NULL || capabilities == NULL || relay == NULL) {
        cJSON_Delete(root);
        cJSON_Delete(capabilities);
        cJSON_Delete(relay);
        return ESP_ERR_NO_MEM;
    }
    const bool root_fields_built = cJSON_AddStringToObject(root, "firmwareVersion",
        app != NULL && app->version[0] != '\0' ? app->version : "unknown") != NULL &&
        cJSON_AddNumberToObject(root, "controlProtocolVersion", 1) != NULL;
    const bool relay_fields_built = cJSON_AddStringToObject(relay, "actuatorType", "RELAY") != NULL &&
        cJSON_AddNumberToObject(relay, "channel", 1) != NULL &&
        cJSON_AddBoolToObject(relay, "supported", true) != NULL &&
        cJSON_AddBoolToObject(relay, "enabled", remote_enabled) != NULL &&
        cJSON_AddNumberToObject(relay, "protocolVersion", 1) != NULL &&
        cJSON_AddNumberToObject(relay, "gpioNumber", 16) != NULL &&
        cJSON_AddBoolToObject(relay, "activeLow", true) != NULL &&
        cJSON_AddStringToObject(relay, "reportedState", state_error == ESP_OK
            ? (relay_state == GREENHOUSE_RELAY_ON ? "ON" : "OFF") : "UNKNOWN") != NULL;
    if (!root_fields_built || !relay_fields_built) {
        cJSON_Delete(relay);
        cJSON_Delete(capabilities);
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    if (!cJSON_AddItemToArray(capabilities, relay)) {
        cJSON_Delete(relay);
        cJSON_Delete(capabilities);
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    if (!cJSON_AddItemToObject(root, "capabilities", capabilities)) {
        cJSON_Delete(capabilities);
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    char *payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (payload == NULL) return ESP_ERR_NO_MEM;

    int status_code = 0;
    char response[1024] = {0};
    const esp_err_t error = greenhouse_http_post_json(
        "/api/v1/device/capabilities", payload, "X-API-Key",
        CONFIG_GREENHOUSE_MQTT_PROVISIONED_DEVICE_API_KEY,
        &status_code, response, sizeof(response));
    free(payload);
    if (error != ESP_OK) return error;
    if (status_code != 200) {
        ESP_LOGW(TAG, "Authenticated firmware capability report returned HTTP %d", status_code);
        return ESP_ERR_INVALID_RESPONSE;
    }
    ESP_LOGI(TAG, "Authenticated firmware capability report accepted: version=%s protocol=1 relay1=%s",
        app != NULL ? app->version : "unknown", remote_enabled ? "enabled" : "disabled");
    return ESP_OK;
}

static void capability_report_task(void *argument)
{
    (void)argument;
    uint32_t retry_delay_ms = 5000;
    for (;;) {
        const esp_err_t error = report_firmware_capabilities();
        if (error == ESP_OK) {
            retry_delay_ms = 5000;
            vTaskDelay(pdMS_TO_TICKS(300000));
        } else {
            ESP_LOGW(TAG, "Firmware capability report deferred: %s; retry in %lu ms",
                esp_err_to_name(error), (unsigned long)retry_delay_ms);
            vTaskDelay(pdMS_TO_TICKS(retry_delay_ms));
            retry_delay_ms = retry_delay_ms < 60000U / 2U ? retry_delay_ms * 2U : 60000U;
        }
    }
}

#if CONFIG_GREENHOUSE_RELAY_REMOTE_COMMANDS_ENABLE
static bool uuid_is_valid(const char *value)
{
    if (value == NULL || strnlen(value, 37) != 36) return false;
    for (size_t index = 0; index < 36; ++index) {
        if (index == 8 || index == 13 || index == 18 || index == 23) {
            if (value[index] != '-') return false;
        } else {
            const char c = value[index];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                  (c >= 'A' && c <= 'F'))) return false;
        }
    }
    return true;
}

static bool object_has_only_keys(const cJSON *object,
                                 const char *const *allowed, size_t allowed_count)
{
    if (!cJSON_IsObject(object)) return false;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, object) {
        bool found = false;
        for (size_t index = 0; index < allowed_count; ++index) {
            if (strcmp(item->string, allowed[index]) == 0) { found = true; break; }
        }
        if (!found) return false;
    }
    return true;
}

static esp_err_t parse_command(const char *payload, size_t payload_length,
                               parsed_command_t *command)
{
    static const char *const keys[] = {
        "version", "commandId", "deviceId", "channel", "operation", "issuedAt", "expiresAt"
    };
    if (payload == NULL || command == NULL || payload_length == 0 ||
        payload_length > COMMAND_PAYLOAD_MAX || memchr(payload, '\0', payload_length) != NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cJSON *root = cJSON_ParseWithLength(payload, payload_length);
    if (root == NULL || !object_has_only_keys(root, keys, sizeof(keys) / sizeof(keys[0]))) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    const cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "version");
    const cJSON *command_id = cJSON_GetObjectItemCaseSensitive(root, "commandId");
    const cJSON *device_id = cJSON_GetObjectItemCaseSensitive(root, "deviceId");
    const cJSON *channel = cJSON_GetObjectItemCaseSensitive(root, "channel");
    const cJSON *operation = cJSON_GetObjectItemCaseSensitive(root, "operation");
    const cJSON *issued_at = cJSON_GetObjectItemCaseSensitive(root, "issuedAt");
    const cJSON *expires_at = cJSON_GetObjectItemCaseSensitive(root, "expiresAt");
    bool valid = cJSON_IsNumber(version) && version->valuedouble == 1.0 &&
        cJSON_IsString(command_id) && uuid_is_valid(command_id->valuestring) &&
        cJSON_IsString(device_id) && strcmp(device_id->valuestring, CONFIG_GREENHOUSE_MQTT_DEVICE_ID) == 0 &&
        cJSON_IsNumber(channel) && channel->valuedouble == 1.0 &&
        cJSON_IsString(operation) &&
        (strcmp(operation->valuestring, "ON") == 0 || strcmp(operation->valuestring, "OFF") == 0) &&
        cJSON_IsString(issued_at) && cJSON_IsString(expires_at) &&
        strnlen(issued_at->valuestring, 25) == 24 && strnlen(expires_at->valuestring, 25) == 24;
    if (valid) {
        memcpy(command->command_id, command_id->valuestring, 37);
        snprintf(command->operation, sizeof(command->operation), "%s", operation->valuestring);
        memcpy(command->issued_at, issued_at->valuestring, 25);
        memcpy(command->expires_at, expires_at->valuestring, 25);
        valid = greenhouse_time_utc_timestamp_to_epoch_milliseconds(command->issued_at,
                                                                       &command->issued_ms) == ESP_OK &&
            greenhouse_time_utc_timestamp_to_epoch_milliseconds(command->expires_at,
                                                                  &command->expires_ms) == ESP_OK &&
            command->expires_ms > command->issued_ms &&
            command->expires_ms - command->issued_ms <= 120000U;
    }
    cJSON_Delete(root);
    return valid ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static esp_err_t build_topic(char *topic, size_t size, const char *suffix)
{
    const int length = snprintf(topic, size, "devices/%s/%s",
                                CONFIG_GREENHOUSE_MQTT_DEVICE_ID, suffix);
    return length < 0 || (size_t)length >= size ? ESP_ERR_INVALID_SIZE : ESP_OK;
}

static esp_err_t publish_ack(const char *command_id, const char *status,
                             const char *error_code, const char *reported_state)
{
    char topic[COMMAND_TOPIC_MAX];
    char occurred_at[25];
    if (build_topic(topic, sizeof(topic), "command-ack") != ESP_OK ||
        greenhouse_time_get_utc_timestamp(occurred_at, sizeof(occurred_at)) != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) return ESP_ERR_NO_MEM;
    bool built = cJSON_AddNumberToObject(root, "version", 1) != NULL &&
        cJSON_AddStringToObject(root, "commandId", command_id) != NULL &&
        cJSON_AddStringToObject(root, "status", status) != NULL &&
        cJSON_AddStringToObject(root, "occurredAt", occurred_at) != NULL;
    if (built && error_code != NULL) built = cJSON_AddStringToObject(root, "errorCode", error_code) != NULL;
    if (built && reported_state != NULL) built = cJSON_AddStringToObject(root, "reportedState", reported_state) != NULL;
    char *payload = built ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    if (payload == NULL) return ESP_ERR_NO_MEM;
    int message_id = -1;
    esp_err_t error = greenhouse_mqtt_publish(topic, payload, strlen(payload), 1, &message_id);
    if (error == ESP_OK) error = greenhouse_mqtt_wait_published(message_id,
                                        CONFIG_GREENHOUSE_MQTT_CONNECT_TIMEOUT_MS);
    free(payload);
    if (error != ESP_OK) {
        ESP_LOGW(TAG, "Command ACK %s publish was not confirmed: %s", status, esp_err_to_name(error));
    }
    return error;
}

static esp_err_t journal_load(command_journal_t *journal)
{
    memset(journal, 0, sizeof(*journal));
    nvs_handle_t handle;
    esp_err_t error = nvs_open("relay_cmd", NVS_READONLY, &handle);
    if (error == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (error != ESP_OK) return error;
    size_t size = sizeof(*journal);
    error = nvs_get_blob(handle, "recent", journal, &size);
    nvs_close(handle);
    if (error == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (error != ESP_OK || size != sizeof(*journal) || journal->magic != COMMAND_JOURNAL_MAGIC ||
        journal->version != COMMAND_JOURNAL_VERSION || journal->next_index >= COMMAND_JOURNAL_ENTRIES) {
        memset(journal, 0, sizeof(*journal));
        return error == ESP_OK ? ESP_ERR_INVALID_CRC : error;
    }
    return ESP_OK;
}

static esp_err_t journal_save(command_journal_t *journal, const parsed_command_t *command,
                              const char *status, const char *reported_state)
{
    if (journal->magic != COMMAND_JOURNAL_MAGIC) {
        memset(journal, 0, sizeof(*journal));
        journal->magic = COMMAND_JOURNAL_MAGIC;
        journal->version = COMMAND_JOURNAL_VERSION;
    }
    command_journal_entry_t *entry = &journal->entries[journal->next_index];
    memset(entry, 0, sizeof(*entry));
    entry->valid = 1;
    memcpy(entry->command_id, command->command_id, sizeof(entry->command_id));
    snprintf(entry->operation, sizeof(entry->operation), "%s", command->operation);
    snprintf(entry->status, sizeof(entry->status), "%s", status);
    if (reported_state != NULL) snprintf(entry->reported_state, sizeof(entry->reported_state), "%s", reported_state);
    journal->next_index = (journal->next_index + 1U) % COMMAND_JOURNAL_ENTRIES;
    nvs_handle_t handle;
    esp_err_t error = nvs_open("relay_cmd", NVS_READWRITE, &handle);
    if (error != ESP_OK) return error;
    error = nvs_set_blob(handle, "recent", journal, sizeof(*journal));
    if (error == ESP_OK) error = nvs_commit(handle);
    nvs_close(handle);
    return error;
}

static const command_journal_entry_t *journal_find(const command_journal_t *journal,
                                                    const char *command_id)
{
    for (size_t index = 0; index < COMMAND_JOURNAL_ENTRIES; ++index) {
        const command_journal_entry_t *entry = &journal->entries[index];
        if (entry->valid && strcmp(entry->command_id, command_id) == 0) return entry;
    }
    return NULL;
}

static void process_command(const command_envelope_t *envelope, command_journal_t *journal)
{
    char expected_topic[COMMAND_TOPIC_MAX];
    if (build_topic(expected_topic, sizeof(expected_topic), "commands") != ESP_OK ||
        strcmp(envelope->topic, expected_topic) != 0) return;
    parsed_command_t command = {0};
    if (parse_command(envelope->payload, envelope->payload_length, &command) != ESP_OK) {
        ESP_LOGW(TAG, "Rejected malformed, unsupported or mismatched device command");
        return;
    }
    uint64_t now_ms = 0;
    if (greenhouse_time_get_trusted_utc_milliseconds(&now_ms) != ESP_OK) {
        ESP_LOGW(TAG, "Command %s held because trusted UTC is unavailable", command.command_id);
        return;
    }
    if (command.issued_ms > now_ms + 30000U || command.expires_ms <= now_ms) {
        (void)publish_ack(command.command_id, "REJECTED", "COMMAND_EXPIRED_OR_INVALID_TIME", NULL);
        return;
    }
    const command_journal_entry_t *previous = journal_find(journal, command.command_id);
    if (previous != NULL) {
        if (strcmp(previous->operation, command.operation) != 0) {
            (void)publish_ack(command.command_id, "REJECTED", "COMMAND_ID_CONFLICT", NULL);
        } else {
            const size_t latest_index = (journal->next_index + COMMAND_JOURNAL_ENTRIES - 1U) %
                                        COMMAND_JOURNAL_ENTRIES;
            const bool still_latest = previous == &journal->entries[latest_index];
            const char *reported_state = strcmp(previous->status, "SUCCEEDED") == 0 && still_latest &&
                previous->reported_state[0] != '\0' ? previous->reported_state : NULL;
            (void)publish_ack(command.command_id, previous->status, NULL, reported_state);
        }
        ESP_LOGI(TAG, "Duplicate command %s handled from persistent journal", command.command_id);
        return;
    }

    (void)publish_ack(command.command_id, "ACCEPTED", NULL, NULL);
    (void)publish_ack(command.command_id, "EXECUTING", NULL, NULL);
    const greenhouse_relay_state_t requested = strcmp(command.operation, "ON") == 0
        ? GREENHOUSE_RELAY_ON : GREENHOUSE_RELAY_OFF;
    const esp_err_t relay_error = greenhouse_relay_set(GREENHOUSE_RELAY_CHANNEL_1, requested);
    if (relay_error != ESP_OK) {
        if (journal_save(journal, &command, "FAILED", NULL) == ESP_OK) {
            (void)publish_ack(command.command_id, "FAILED", "GPIO_OUTPUT_READBACK_FAILED", NULL);
        } else {
            ESP_LOGE(TAG, "Unable to persist failed command result; leaving outcome unacknowledged");
        }
        return;
    }
    const char *state = requested == GREENHOUSE_RELAY_ON ? "ON" : "OFF";
    if (journal_save(journal, &command, "SUCCEEDED", state) != ESP_OK) {
        ESP_LOGE(TAG, "GPIO output was read back but terminal command evidence could not be persisted; Backend will observe an uncertain outcome");
        return;
    }
    ESP_LOGI(TAG, "Firmware GPIO output readback verified: commandId=%s channel=1 state=%s",
             command.command_id, state);
    (void)publish_ack(command.command_id, "SUCCEEDED", NULL, state);
}

static void command_mqtt_event_handler(const greenhouse_mqtt_event_t *event, void *context)
{
    (void)context;
    if (event == NULL || s_connection_events == NULL) return;
    if (event->type == GREENHOUSE_MQTT_EVENT_CONNECTED) {
        portENTER_CRITICAL(&s_connection_mux);
        s_connection_generation++;
        s_subscribed = false;
        portEXIT_CRITICAL(&s_connection_mux);
        xEventGroupSetBits(s_connection_events, COMMAND_CONNECTED_BIT);
        return;
    }
    if (event->type == GREENHOUSE_MQTT_EVENT_DISCONNECTED) {
        portENTER_CRITICAL(&s_connection_mux);
        s_connection_generation++;
        s_subscribed = false;
        portEXIT_CRITICAL(&s_connection_mux);
        xEventGroupClearBits(s_connection_events, COMMAND_CONNECTED_BIT);
        return;
    }
    if (event->type != GREENHOUSE_MQTT_EVENT_MESSAGE || event->topic == NULL ||
        event->payload == NULL || s_command_queue == NULL) return;
    const size_t topic_length = strnlen(event->topic, COMMAND_TOPIC_MAX);
    if (topic_length == 0 || topic_length >= COMMAND_TOPIC_MAX ||
        event->payload_length == 0 || event->payload_length > COMMAND_PAYLOAD_MAX) return;
    command_envelope_t envelope = { .payload_length = event->payload_length };
    memcpy(envelope.topic, event->topic, topic_length + 1U);
    memcpy(envelope.payload, event->payload, event->payload_length);
    envelope.payload[event->payload_length] = '\0';
    if (xQueueSend(s_command_queue, &envelope, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Command queue is full; command will remain unacknowledged for Backend retry");
    }
}

static void relay_command_task(void *argument)
{
    (void)argument;
    command_journal_t journal;
    if (journal_load(&journal) != ESP_OK) {
        ESP_LOGW(TAG, "Persistent command deduplication journal is unavailable; remote execution is paused");
        vTaskDelete(NULL);
        return;
    }
    char topic[COMMAND_TOPIC_MAX];
    if (build_topic(topic, sizeof(topic), "commands") != ESP_OK) {
        vTaskDelete(NULL);
        return;
    }
    for (;;) {
        const EventBits_t bits = xEventGroupWaitBits(s_connection_events,
            COMMAND_CONNECTED_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(1000));
        if ((bits & COMMAND_CONNECTED_BIT) == 0) {
            continue;
        }
        portENTER_CRITICAL(&s_connection_mux);
        const uint32_t connection_generation = s_connection_generation;
        const bool subscribed = s_subscribed;
        portEXIT_CRITICAL(&s_connection_mux);
        if (!subscribed) {
            const esp_err_t error = greenhouse_mqtt_subscribe(topic, 1,
                CONFIG_GREENHOUSE_MQTT_CONNECT_TIMEOUT_MS);
            if (error != ESP_OK) {
                ESP_LOGW(TAG, "Device command subscription not authorized/confirmed; retrying after connection recovery: %s",
                         esp_err_to_name(error));
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
            }
            portENTER_CRITICAL(&s_connection_mux);
            const bool same_connection = connection_generation == s_connection_generation;
            if (same_connection) s_subscribed = true;
            portEXIT_CRITICAL(&s_connection_mux);
            if (!same_connection) continue;
            ESP_LOGI(TAG, "Protocol v1 command topic subscribed after successful SUBACK: %s", topic);
        }
        command_envelope_t envelope;
        if (xQueueReceive(s_command_queue, &envelope, pdMS_TO_TICKS(500)) == pdTRUE) {
            if ((xEventGroupGetBits(s_connection_events) & COMMAND_CONNECTED_BIT) != 0) {
                process_command(&envelope, &journal);
            }
        }
    }
}
#endif

esp_err_t greenhouse_relay_command_start(void)
{
    if (!s_report_started) {
        if (xTaskCreate(capability_report_task, "device_capability_report", 4096,
                        NULL, 4, NULL) != pdPASS) return ESP_ERR_NO_MEM;
        s_report_started = true;
    }
#if !CONFIG_GREENHOUSE_RELAY_REMOTE_COMMANDS_ENABLE
    ESP_LOGI(TAG, "Remote Relay Channel 1 commands disabled; authenticated firmware capability reporting remains active");
    return ESP_OK;
#else
    if (s_started) return ESP_OK;
    s_command_queue = xQueueCreate(COMMAND_QUEUE_DEPTH, sizeof(command_envelope_t));
    s_connection_events = xEventGroupCreate();
    if (s_command_queue == NULL || s_connection_events == NULL) return ESP_ERR_NO_MEM;
    esp_err_t error = greenhouse_mqtt_register_event_handler(command_mqtt_event_handler, NULL);
    if (error != ESP_OK) return error;
    if (xTaskCreate(relay_command_task, "relay_command", 8192, NULL, 6, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s_started = true;
    ESP_LOGW(TAG, "Remote Relay Channel 1 command processor enabled: GPIO%d active-low; contact feedback unavailable",
             CONFIG_GREENHOUSE_RELAY_GPIO);
    return ESP_OK;
#endif
}
