#include "greenhouse_telemetry.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "greenhouse_mqtt.h"
#include "greenhouse_telemetry_queue.h"
#include "greenhouse_telemetry_delivery_policy.h"
#include "greenhouse_telemetry_ack_gate.h"
#include "greenhouse_time.h"

#define TELEMETRY_MAX_PACKET_SIZE GREENHOUSE_TELEMETRY_QUEUE_MAX_PACKET_SIZE
#define TELEMETRY_ACK_TOPIC_MAX 128
#define TELEMETRY_ACK_PAYLOAD_MAX 8192
#define TELEMETRY_ACK_QUEUE_DEPTH 2
#define TELEMETRY_DISCONNECTED_BIT BIT0

static const char *TAG = "GREENHOUSE_TELEMETRY";
static QueueHandle_t s_ack_queue;
static EventGroupHandle_t s_connection_events;
static TaskHandle_t s_delivery_task;
static bool s_started;
static volatile bool s_subscribed;
static uint32_t s_connection_generation;
static portMUX_TYPE s_connection_mux = portMUX_INITIALIZER_UNLOCKED;
static greenhouse_telemetry_ack_gate_t s_ack_gate;
static portMUX_TYPE s_ack_gate_mux = portMUX_INITIALIZER_UNLOCKED;

typedef struct {
    size_t topic_length;
    size_t payload_length;
    char topic[TELEMETRY_ACK_TOPIC_MAX];
    char payload[TELEMETRY_ACK_PAYLOAD_MAX + 1];
} telemetry_ack_envelope_t;

typedef struct {
    const char *metric;
    double value;
    const char *unit;
} greenhouse_test_measurement_t;

static const greenhouse_test_measurement_t s_test_measurements[] = {
    {"temp_ambient_1", 24.5, "celsius"},
    {"humidity_ambient_1", 90.0, "percent"},
    {"co2_level", 1200.0, "ppm"},
};

static esp_err_t build_topic(char *topic, size_t topic_size, const char *suffix);

static void telemetry_mqtt_event_handler(const greenhouse_mqtt_event_t *event,
                                         void *context)
{
    (void)context;
    if (event == NULL) return;
    if (event->type == GREENHOUSE_MQTT_EVENT_CONNECTED) {
        portENTER_CRITICAL(&s_connection_mux);
        s_connection_generation++;
        s_subscribed = false;
        portEXIT_CRITICAL(&s_connection_mux);
        xEventGroupClearBits(s_connection_events, TELEMETRY_DISCONNECTED_BIT);
        return;
    }
    if (event->type == GREENHOUSE_MQTT_EVENT_DISCONNECTED) {
        portENTER_CRITICAL(&s_connection_mux);
        s_connection_generation++;
        s_subscribed = false;
        portEXIT_CRITICAL(&s_connection_mux);
        xEventGroupSetBits(s_connection_events, TELEMETRY_DISCONNECTED_BIT);
        return;
    }
    if (event->type != GREENHOUSE_MQTT_EVENT_MESSAGE || event->topic == NULL ||
        event->payload == NULL || s_ack_queue == NULL) return;
    const size_t topic_length = strnlen(event->topic, TELEMETRY_ACK_TOPIC_MAX);
    if (topic_length == 0 || topic_length >= TELEMETRY_ACK_TOPIC_MAX ||
        event->payload_length == 0 || event->payload_length > TELEMETRY_ACK_PAYLOAD_MAX) {
        ESP_LOGW(TAG, "Discarding oversized or empty application ACK envelope");
        return;
    }
    char expected_topic[TELEMETRY_ACK_TOPIC_MAX];
    if (build_topic(expected_topic, sizeof(expected_topic), "ack") != ESP_OK ||
        strcmp(event->topic, expected_topic) != 0) {
        ESP_LOGW(TAG, "Ignoring application message received outside the device ACK topic");
        return;
    }
    greenhouse_telemetry_ack_message_t ack;
    if (greenhouse_telemetry_parse_ack(event->payload, event->payload_length, &ack) != ESP_OK) {
        ESP_LOGW(TAG, "Discarding malformed or unsupported Backend ACK envelope");
        return;
    }
    portENTER_CRITICAL(&s_ack_gate_mux);
    const bool reserved = greenhouse_telemetry_ack_gate_try_reserve(&s_ack_gate, ack.message_id);
    portEXIT_CRITICAL(&s_ack_gate_mux);
    if (!reserved) {
        ESP_LOGD(TAG, "Ignoring duplicate or non-inflight Backend ACK: messageId=%s", ack.message_id);
        return;
    }
    telemetry_ack_envelope_t *envelope = calloc(1, sizeof(*envelope));
    if (envelope == NULL) {
        portENTER_CRITICAL(&s_ack_gate_mux);
        greenhouse_telemetry_ack_gate_release(&s_ack_gate, ack.message_id);
        portEXIT_CRITICAL(&s_ack_gate_mux);
        ESP_LOGW(TAG, "Unable to allocate bounded Backend ACK handoff buffer");
        return;
    }
    envelope->topic_length = topic_length;
    envelope->payload_length = event->payload_length;
    memcpy(envelope->topic, event->topic, topic_length + 1);
    memcpy(envelope->payload, event->payload, event->payload_length);
    envelope->payload[event->payload_length] = '\0';
    if (xQueueSend(s_ack_queue, envelope, 0) != pdTRUE) {
        portENTER_CRITICAL(&s_ack_gate_mux);
        greenhouse_telemetry_ack_gate_release(&s_ack_gate, ack.message_id);
        portEXIT_CRITICAL(&s_ack_gate_mux);
        ESP_LOGW(TAG, "ACK handoff queue full; terminal ACK will be recovered by telemetry retry");
    }
    free(envelope);
}

static esp_err_t build_topic(char *topic, size_t topic_size, const char *suffix)
{
    const int length = snprintf(topic, topic_size, "devices/%s/%s",
                                CONFIG_GREENHOUSE_MQTT_DEVICE_ID, suffix);
    return length < 0 || (size_t)length >= topic_size ? ESP_ERR_INVALID_SIZE : ESP_OK;
}

static esp_err_t subscribe_ack_topic(void)
{
    uint32_t connection_generation;
    portENTER_CRITICAL(&s_connection_mux);
    connection_generation = s_connection_generation;
    portEXIT_CRITICAL(&s_connection_mux);
    char topic[TELEMETRY_ACK_TOPIC_MAX];
    esp_err_t error = build_topic(topic, sizeof(topic), "ack");
    if (error != ESP_OK) return error;
    error = greenhouse_mqtt_subscribe(topic, 1, CONFIG_GREENHOUSE_MQTT_CONNECT_TIMEOUT_MS);
    if (error == ESP_OK) {
        xEventGroupClearBits(s_connection_events, TELEMETRY_DISCONNECTED_BIT);
        portENTER_CRITICAL(&s_connection_mux);
        const bool same_connection = connection_generation == s_connection_generation;
        if (same_connection) s_subscribed = true;
        portEXIT_CRITICAL(&s_connection_mux);
        if (!same_connection) return ESP_ERR_INVALID_STATE;
        ESP_LOGI(TAG, "Backend ACK subscription is active after successful SUBACK");
    }
    return error;
}

static esp_err_t ensure_mqtt_ready(void)
{
    if (s_subscribed) return ESP_OK;
    esp_err_t error = greenhouse_mqtt_wait_connected(1000);
    if (error != ESP_OK) {
        ESP_LOGW(TAG, "Telemetry delivery waiting for MQTT connection");
        error = greenhouse_mqtt_reconnect_bounded();
        if (error != ESP_OK) return error;
    }
    error = subscribe_ack_topic();
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "ACK subscription is not active; telemetry publish remains blocked");
    }
    return error;
}

static esp_err_t get_delivery_utc(uint64_t *now_utc_milliseconds)
{
    return greenhouse_time_get_trusted_utc_milliseconds(now_utc_milliseconds);
}

static esp_err_t expire_delivery_queue(uint64_t now_utc_milliseconds,
                                       size_t *expired_count)
{
    return greenhouse_telemetry_queue_expire(now_utc_milliseconds, expired_count);
}

static void schedule_retry(const greenhouse_telemetry_queue_record_t *record)
{
    const uint32_t delay_ms = greenhouse_mqtt_reconnect_delay_ms(
        CONFIG_GREENHOUSE_TELEMETRY_RETRY_BASE_MS,
        CONFIG_GREENHOUSE_TELEMETRY_RETRY_MAX_MS,
        record->retry_count == UINT8_MAX ? UINT8_MAX : (uint32_t)record->retry_count + 1U,
        esp_random());
    ESP_LOGW(TAG, "Retry scheduled: record_id=%llu retry=%u delay_ms=%u",
             (unsigned long long)record->record_id, (unsigned int)record->retry_count,
             (unsigned int)delay_ms);
    vTaskDelay(pdMS_TO_TICKS(delay_ms));
}

static void commit_transition_until_success(
    uint64_t record_id,
    greenhouse_telemetry_record_event_t event,
    const char *reason)
{
    for (;;) {
        const esp_err_t error = greenhouse_telemetry_queue_transition(record_id, event, reason);
        if (error == ESP_OK) return;
        ESP_LOGE(TAG, "Durable state transition is pending retry: record_id=%llu error=%s",
                 (unsigned long long)record_id, esp_err_to_name(error));
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static void commit_drop_until_success(
    uint64_t record_id,
    const greenhouse_telemetry_ack_message_t *ack)
{
    const char *reason = ack->has_reason ? ack->reason : "BACKEND_DROP";
    for (;;) {
        const esp_err_t error = greenhouse_telemetry_queue_transition(
            record_id, GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DROP, reason);
        if (error == ESP_OK) return;
        ESP_LOGE(TAG, "Durable DROP terminal commit is pending retry: record_id=%llu error=%s",
                 (unsigned long long)record_id, esp_err_to_name(error));
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static esp_err_t wait_for_terminal_ack(const greenhouse_telemetry_queue_record_t *record,
                                       greenhouse_telemetry_ack_message_t *accepted_ack,
                                       telemetry_ack_envelope_t **accepted_envelope)
{
    char expected_topic[TELEMETRY_ACK_TOPIC_MAX];
    esp_err_t error = build_topic(expected_topic, sizeof(expected_topic), "ack");
    if (error != ESP_OK) return error;
    const TickType_t started = xTaskGetTickCount();
    const TickType_t timeout = pdMS_TO_TICKS(CONFIG_GREENHOUSE_TELEMETRY_ACK_TIMEOUT_MS);
    telemetry_ack_envelope_t *envelope = malloc(sizeof(*envelope));
    if (envelope == NULL) return ESP_ERR_NO_MEM;
    while ((xTaskGetTickCount() - started) < timeout) {
        if ((xEventGroupGetBits(s_connection_events) & TELEMETRY_DISCONNECTED_BIT) != 0) {
            free(envelope);
            return ESP_ERR_INVALID_STATE;
        }
        if (xQueueReceive(s_ack_queue, envelope, pdMS_TO_TICKS(250)) != pdTRUE) continue;
        if (strcmp(envelope->topic, expected_topic) != 0) {
            ESP_LOGW(TAG, "Ignoring ACK received on an unexpected topic");
            continue;
        }
        greenhouse_telemetry_ack_message_t ack;
        error = greenhouse_telemetry_parse_ack(envelope->payload, envelope->payload_length, &ack);
        if (error != ESP_OK) {
            ESP_LOGW(TAG, "Ignoring malformed or unsupported Backend ACK: %s", esp_err_to_name(error));
            continue;
        }

        if (strcmp(record->message_id, ack.message_id) != 0) {
            ESP_LOGW(TAG, "Ignoring unrelated or delayed ACK: record_id=%llu ack_messageId=%s",
                     (unsigned long long)record->record_id, ack.message_id);
            continue;
        }
        *accepted_ack = ack;
        *accepted_envelope = envelope;
        return ESP_OK;
    }
    free(envelope);
    return ESP_ERR_TIMEOUT;
}

static void telemetry_delivery_task(void *argument)
{
    (void)argument;
    bool waiting_for_trusted_time = false;
    char telemetry_topic[TELEMETRY_ACK_TOPIC_MAX];
    if (build_topic(telemetry_topic, sizeof(telemetry_topic), "telemetry") != ESP_OK) {
        ESP_LOGE(TAG, "Telemetry topic exceeds supported length; delivery task stopped");
        vTaskDelete(NULL);
        return;
    }

    for (;;) {
        uint64_t now_utc_milliseconds = 0;
        size_t expired_count = 0;
        esp_err_t error = greenhouse_telemetry_prepare_delivery_cycle(
            get_delivery_utc, expire_delivery_queue, ensure_mqtt_ready, &expired_count);
        if (error == ESP_ERR_INVALID_STATE) {
            if (!waiting_for_trusted_time) {
                ESP_LOGW(TAG, "Telemetry delivery paused until trusted UTC time is synchronized");
                waiting_for_trusted_time = true;
            }
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        if (waiting_for_trusted_time) {
            ESP_LOGI(TAG, "Trusted UTC time is available; telemetry delivery resumed");
            waiting_for_trusted_time = false;
        }
        if (error != ESP_OK) {
            ESP_LOGW(TAG, "Telemetry delivery cycle is waiting for storage or MQTT readiness: %s",
                     esp_err_to_name(error));
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        if (expired_count > 0) {
            ESP_LOGI(TAG, "Expired %u telemetry packet(s) by their original sample deadline",
                     (unsigned int)expired_count);
            continue;
        }
        error = greenhouse_time_get_trusted_utc_milliseconds(&now_utc_milliseconds);
        if (error != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        greenhouse_telemetry_queue_record_t record;
        error = greenhouse_telemetry_queue_next_pending(&record);
        if (error == ESP_ERR_NOT_FOUND) {
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        if (error != ESP_OK) {
            ESP_LOGE(TAG, "Unable to inspect telemetry queue: %s", esp_err_to_name(error));
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        portENTER_CRITICAL(&s_ack_gate_mux);
        greenhouse_telemetry_ack_gate_set_active(&s_ack_gate, record.message_id);
        portEXIT_CRITICAL(&s_ack_gate_mux);

        ESP_LOGI(TAG, "MQTT publish attempt: record_id=%llu messageId=%s topic=%s qos=1 bytes=%u retry=%u",
                 (unsigned long long)record.record_id, record.message_id,
                 telemetry_topic, (unsigned int)record.payload_length,
                 (unsigned int)record.retry_count);
        error = greenhouse_telemetry_queue_transition(
            record.record_id, GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_STARTED, NULL);
        if (error != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        char *payload = malloc(TELEMETRY_MAX_PACKET_SIZE + 1U);
        if (payload == NULL) {
            commit_transition_until_success(record.record_id,
                GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_FAILED, NULL);
            schedule_retry(&record);
            continue;
        }
        size_t payload_length = 0;
        error = greenhouse_telemetry_queue_read_payload(
            record.record_id, payload, TELEMETRY_MAX_PACKET_SIZE + 1U, &payload_length);
        if (error != ESP_OK) {
            free(payload);
            ESP_LOGE(TAG, "Persisted telemetry record cannot be read: record_id=%llu error=%s",
                     (unsigned long long)record.record_id, esp_err_to_name(error));
            commit_transition_until_success(record.record_id,
                GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_FAILED, "LOCAL_RECORD_READ_FAILED");
            schedule_retry(&record);
            continue;
        }

        error = greenhouse_time_get_trusted_utc_milliseconds(&now_utc_milliseconds);
        if (error != ESP_OK) {
            commit_transition_until_success(record.record_id,
                GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_FAILED, "UTC_TIME_UNTRUSTED");
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        if (now_utc_milliseconds >= record.expires_at) {
            size_t ignored = 0;
            error = greenhouse_telemetry_queue_expire(now_utc_milliseconds, &ignored);
            if (error != ESP_OK) ESP_LOGE(TAG, "Unable to commit packet expiration: %s", esp_err_to_name(error));
            vTaskDelay(pdMS_TO_TICKS(250));
            continue;
        }

        int mqtt_packet_id = -1;
        error = greenhouse_mqtt_publish(telemetry_topic, payload, payload_length, 1,
                                        &mqtt_packet_id);
        free(payload);
        if (error != ESP_OK) {
            commit_transition_until_success(record.record_id,
                GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_FAILED, NULL);
            schedule_retry(&record);
            continue;
        }
        commit_transition_until_success(
            record.record_id, GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_ACCEPTED, NULL);

        error = greenhouse_mqtt_wait_published(mqtt_packet_id,
                                                CONFIG_GREENHOUSE_MQTT_CONNECT_TIMEOUT_MS);
        if (error != ESP_OK) {
            commit_transition_until_success(record.record_id,
                GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBLISH_FAILED, NULL);
            schedule_retry(&record);
            continue;
        }
        ESP_LOGI(TAG, "Broker PUBACK received: record_id=%llu mqtt_packet_id=%d; awaiting Backend ACK",
                 (unsigned long long)record.record_id, mqtt_packet_id);
        commit_transition_until_success(
            record.record_id, GREENHOUSE_TELEMETRY_RECORD_EVENT_PUBACK_RECEIVED, NULL);

        greenhouse_telemetry_ack_message_t ack;
        telemetry_ack_envelope_t *ack_envelope = NULL;
        error = wait_for_terminal_ack(&record, &ack, &ack_envelope);
        if (error == ESP_OK) {
            error = greenhouse_time_get_trusted_utc_milliseconds(&now_utc_milliseconds);
            if (error != ESP_OK || now_utc_milliseconds >= record.expires_at) {
                free(ack_envelope);
                if (error == ESP_OK) {
                    size_t ignored = 0;
                    error = greenhouse_telemetry_queue_expire(now_utc_milliseconds, &ignored);
                } else {
                    commit_transition_until_success(record.record_id,
                        GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_TIMEOUT, "UTC_TIME_UNTRUSTED");
                }
                if (error != ESP_OK) {
                    ESP_LOGE(TAG, "Unable to verify packet lifetime before terminal ACK commit: %s", esp_err_to_name(error));
                }
                continue;
            }
            const bool done = ack.outcome == GREENHOUSE_TELEMETRY_ACK_DONE;
            if (done) {
                commit_transition_until_success(
                    record.record_id, GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_DONE, NULL);
            } else {
                commit_drop_until_success(record.record_id, &ack);
            }
            portENTER_CRITICAL(&s_ack_gate_mux);
            greenhouse_telemetry_ack_gate_clear(&s_ack_gate, record.message_id);
            portEXIT_CRITICAL(&s_ack_gate_mux);
            free(ack_envelope);
            if (done) {
                ESP_LOGI(TAG, "Backend terminal ACK outcome=DONE; journal retirement committed: record_id=%llu messageId=%s recordedAt=%s",
                         (unsigned long long)record.record_id, record.message_id,
                         record.recorded_at);
            } else {
                ESP_LOGW(TAG, "Backend terminal ACK outcome=DROP; journal retirement committed: record_id=%llu messageId=%s reason=%s rejected=%d",
                         (unsigned long long)record.record_id, record.message_id,
                         ack.has_reason ? ack.reason : "unspecified",
                         ack.has_rejected ? ack.rejected_count : 0);
            }
            greenhouse_telemetry_queue_stats_t stats;
            if (greenhouse_telemetry_queue_stats(&stats) == ESP_OK &&
                stats.pending_count + stats.dropped_count +
                    stats.expired_count >= CONFIG_GREENHOUSE_TELEMETRY_QUEUE_HIGH_WATER) {
                ESP_LOGW(TAG, "Telemetry queue high-water mark reached: pending=%u dropped=%u expired=%u",
                         (unsigned int)stats.pending_count, (unsigned int)stats.dropped_count,
                         (unsigned int)stats.expired_count);
            }
            continue;
        }

        const greenhouse_telemetry_record_event_t retry_event = error == ESP_ERR_INVALID_STATE
            ? GREENHOUSE_TELEMETRY_RECORD_EVENT_DISCONNECTED
            : GREENHOUSE_TELEMETRY_RECORD_EVENT_ACK_TIMEOUT;
        commit_transition_until_success(record.record_id, retry_event, NULL);
        if (error == ESP_ERR_TIMEOUT) schedule_retry(&record);
    }
}

esp_err_t greenhouse_telemetry_prepare(void)
{
    esp_err_t error = greenhouse_telemetry_queue_init();
    if (error != ESP_OK) return error;
    greenhouse_telemetry_queue_stats_t stats;
    error = greenhouse_telemetry_queue_stats(&stats);
    if (error == ESP_OK) {
        const size_t occupancy = stats.pending_count + stats.completed_count +
                                 stats.dropped_count + stats.expired_count;
        ESP_LOGI(TAG, "Flash journal ready: max_live_records=%u high_water=%u occupancy=%u pending=%u free_bytes=%u/%u",
                 (unsigned int)GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS,
                 (unsigned int)CONFIG_GREENHOUSE_TELEMETRY_QUEUE_HIGH_WATER,
                 (unsigned int)occupancy, (unsigned int)stats.pending_count,
                 (unsigned int)stats.free_bytes, (unsigned int)stats.capacity_bytes);
    }
    return error;
}

esp_err_t greenhouse_telemetry_start(void)
{
    if (s_started) return ESP_OK;
    esp_err_t error = greenhouse_telemetry_prepare();
    if (error != ESP_OK) return error;
    s_ack_queue = xQueueCreate(TELEMETRY_ACK_QUEUE_DEPTH, sizeof(telemetry_ack_envelope_t));
    s_connection_events = xEventGroupCreate();
    if (s_ack_queue == NULL || s_connection_events == NULL) return ESP_ERR_NO_MEM;
    error = greenhouse_mqtt_register_event_handler(telemetry_mqtt_event_handler, NULL);
    if (error != ESP_OK) return error;
    if (xTaskCreate(telemetry_delivery_task, "telemetry_delivery", 8192, NULL, 5,
                    &s_delivery_task) != pdPASS) return ESP_ERR_NO_MEM;
    s_started = true;
    ESP_LOGI(TAG, "Durable telemetry delivery service started");
    return ESP_OK;
}

esp_err_t greenhouse_telemetry_submit_batch(
    const char *recorded_at,
    const greenhouse_telemetry_reading_t *readings,
    size_t reading_count,
    char message_id_out[37],
    uint64_t *record_id_out)
{
    if (message_id_out != NULL) message_id_out[0] = '\0';
    if (record_id_out != NULL) *record_id_out = 0;
    if (!s_started) return ESP_ERR_INVALID_STATE;
    char *payload = malloc(TELEMETRY_MAX_PACKET_SIZE + 1U);
    if (payload == NULL) return ESP_ERR_NO_MEM;
    char message_id[37];
    esp_err_t error = greenhouse_telemetry_generate_message_id(message_id);
    if (error != ESP_OK) {
        free(payload);
        return error;
    }
    size_t payload_length = 0;
    error = greenhouse_telemetry_build_batch_packet(
        message_id, recorded_at, readings, reading_count, payload,
        TELEMETRY_MAX_PACKET_SIZE + 1U, &payload_length);
    if (error == ESP_OK) {
        uint64_t record_id = 0;
        error = greenhouse_telemetry_queue_enqueue(
            message_id, recorded_at, payload, payload_length, &record_id);
        if (error == ESP_OK) {
            if (message_id_out != NULL) memcpy(message_id_out, message_id, sizeof(message_id));
            if (record_id_out != NULL) *record_id_out = record_id;
            ESP_LOGI(TAG, "Telemetry batch accepted into durable queue: record_id=%llu messageId=%s readings=%u bytes=%u",
                     (unsigned long long)record_id, message_id, (unsigned int)reading_count,
                     (unsigned int)payload_length);
        }
    }
    free(payload);
    return error;
}

esp_err_t greenhouse_telemetry_send_test_batch(void)
{
    char recorded_at[25];
    esp_err_t error = greenhouse_time_get_utc_timestamp(recorded_at, sizeof(recorded_at));
    if (error != ESP_OK) return error;
    greenhouse_telemetry_reading_t readings[
        sizeof(s_test_measurements) / sizeof(s_test_measurements[0])];
    for (size_t index = 0; index < sizeof(s_test_measurements) / sizeof(s_test_measurements[0]); ++index) {
        readings[index].metric = s_test_measurements[index].metric;
        readings[index].value = s_test_measurements[index].value;
        ESP_LOGI(TAG, "Simulated demo reading: %s=%.3f %s",
                 s_test_measurements[index].metric, s_test_measurements[index].value,
                 s_test_measurements[index].unit);
    }
    return greenhouse_telemetry_submit_batch(
        recorded_at, readings, sizeof(readings) / sizeof(readings[0]), NULL, NULL);
}
