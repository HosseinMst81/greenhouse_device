#include "greenhouse_telemetry.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "greenhouse_mqtt.h"
#include "greenhouse_time.h"

#define TELEMETRY_MAX_PACKET_SIZE 16384
#define TELEMETRY_ACK_RECEIVED_BIT BIT0
#define TELEMETRY_ACK_DISCONNECTED_BIT BIT2

static const char *TAG = "GREENHOUSE_TELEMETRY";
static EventGroupHandle_t s_ack_events;
static greenhouse_telemetry_transaction_t s_transaction;
static greenhouse_telemetry_ack_message_t s_ack_message;
static portMUX_TYPE s_ack_lock = portMUX_INITIALIZER_UNLOCKED;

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

static void telemetry_mqtt_event_handler(const greenhouse_mqtt_event_t *event,
                                         void *context)
{
    (void)context;
    if (event == NULL || s_ack_events == NULL) {
        return;
    }
    if (event->type == GREENHOUSE_MQTT_EVENT_DISCONNECTED) {
        xEventGroupSetBits(s_ack_events, TELEMETRY_ACK_DISCONNECTED_BIT);
        return;
    }
    if (event->type != GREENHOUSE_MQTT_EVENT_MESSAGE ||
        event->topic == NULL || event->payload == NULL) {
        return;
    }

    char expected_topic[96];
    const int topic_length = snprintf(expected_topic, sizeof(expected_topic),
                                      "devices/%s/ack", CONFIG_GREENHOUSE_MQTT_DEVICE_ID);
    if (topic_length < 0 || (size_t)topic_length >= sizeof(expected_topic) ||
        strcmp(event->topic, expected_topic) != 0) {
        return;
    }

    greenhouse_telemetry_ack_message_t ack;
    const esp_err_t error = greenhouse_telemetry_parse_ack(
        event->payload, event->payload_length, &ack);
    if (error != ESP_OK) {
        ESP_LOGW(TAG, "Ignoring malformed or unsupported Backend ACK JSON: %s",
                 esp_err_to_name(error));
        return;
    }
    portENTER_CRITICAL(&s_ack_lock);
    const bool accepted = greenhouse_telemetry_transaction_accept_ack(&s_transaction, &ack);
    if (accepted) {
        s_ack_message = ack;
    }
    portEXIT_CRITICAL(&s_ack_lock);
    if (!accepted) {
        ESP_LOGW(TAG, "Ignoring duplicate, late, or unrelated Backend ACK (recordedAt=%s)",
                 ack.recorded_at);
        return;
    }
    ESP_LOGI(TAG, "Received Backend terminal ACK: %s (recordedAt=%s)",
             ack.outcome == GREENHOUSE_TELEMETRY_ACK_DONE ? "DONE" : "DROP",
             ack.recorded_at);
    xEventGroupSetBits(s_ack_events, TELEMETRY_ACK_RECEIVED_BIT);
}

esp_err_t greenhouse_telemetry_send_test_batch(void)
{
    char ack_topic[96];
    char telemetry_topic[96];
    const int ack_topic_length = snprintf(ack_topic, sizeof(ack_topic),
                                          "devices/%s/ack", CONFIG_GREENHOUSE_MQTT_DEVICE_ID);
    const int telemetry_topic_length = snprintf(telemetry_topic, sizeof(telemetry_topic),
                                                "devices/%s/telemetry",
                                                CONFIG_GREENHOUSE_MQTT_DEVICE_ID);
    if (ack_topic_length < 0 || (size_t)ack_topic_length >= sizeof(ack_topic) ||
        telemetry_topic_length < 0 || (size_t)telemetry_topic_length >= sizeof(telemetry_topic)) {
        return ESP_ERR_INVALID_SIZE;
    }

    if (s_ack_events == NULL) {
        s_ack_events = xEventGroupCreate();
        if (s_ack_events == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    xEventGroupClearBits(s_ack_events,
                         TELEMETRY_ACK_RECEIVED_BIT | TELEMETRY_ACK_DISCONNECTED_BIT);
    esp_err_t error = greenhouse_mqtt_register_event_handler(
        telemetry_mqtt_event_handler, NULL);
    if (error != ESP_OK) {
        return error;
    }

    error = greenhouse_mqtt_subscribe(ack_topic, 1,
                                      CONFIG_GREENHOUSE_MQTT_CONNECT_TIMEOUT_MS);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Operational ACK topic subscription was not authorized");
        return error;
    }

    char recorded_at[25];
    error = greenhouse_time_get_utc_timestamp(recorded_at, sizeof(recorded_at));
    if (error != ESP_OK) {
        return error;
    }

    greenhouse_telemetry_reading_t readings[
        sizeof(s_test_measurements) / sizeof(s_test_measurements[0])];
    for (size_t index = 0; index < sizeof(s_test_measurements) / sizeof(s_test_measurements[0]); ++index) {
        readings[index].metric = s_test_measurements[index].metric;
        readings[index].value = s_test_measurements[index].value;
        ESP_LOGI(TAG, "Simulated test reading: %s=%.3f %s",
                 s_test_measurements[index].metric, s_test_measurements[index].value,
                 s_test_measurements[index].unit);
    }

    char *payload = malloc(TELEMETRY_MAX_PACKET_SIZE + 1);
    if (payload == NULL) {
        return ESP_ERR_NO_MEM;
    }
    size_t payload_size = 0;
    const size_t reading_count = sizeof(readings) / sizeof(readings[0]);
    error = greenhouse_telemetry_build_batch_packet(recorded_at, readings, reading_count,
                                                    payload, TELEMETRY_MAX_PACKET_SIZE + 1,
                                                    &payload_size);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Batch packet validation or serialization failed: %s",
                 esp_err_to_name(error));
        free(payload);
        return error;
    }
    ESP_LOGI(TAG, "Constructed one batch packet: readings=%u, bytes=%u, recordedAt=%s",
             (unsigned int)reading_count, (unsigned int)payload_size, recorded_at);

    portENTER_CRITICAL(&s_ack_lock);
    error = greenhouse_telemetry_transaction_begin(&s_transaction, recorded_at);
    portEXIT_CRITICAL(&s_ack_lock);
    if (error != ESP_OK) {
        free(payload);
        return error;
    }

    int message_id = -1;
    error = greenhouse_mqtt_publish(telemetry_topic, payload, payload_size, 1, &message_id);
    free(payload);
    if (error != ESP_OK) {
        portENTER_CRITICAL(&s_ack_lock);
        (void)greenhouse_telemetry_transaction_end(
            &s_transaction, GREENHOUSE_TELEMETRY_ACK_ABORTED);
        portEXIT_CRITICAL(&s_ack_lock);
        return error;
    }
    error = greenhouse_mqtt_wait_published(message_id,
                                            CONFIG_GREENHOUSE_MQTT_CONNECT_TIMEOUT_MS);
    if (error != ESP_OK) {
        portENTER_CRITICAL(&s_ack_lock);
        (void)greenhouse_telemetry_transaction_end(
            &s_transaction, GREENHOUSE_TELEMETRY_ACK_ABORTED);
        portEXIT_CRITICAL(&s_ack_lock);
        ESP_LOGE(TAG, "Broker PUBACK was not received; Backend persistence is unconfirmed");
        return error;
    }
    ESP_LOGI(TAG, "Broker PUBACK received; waiting for terminal Backend Worker ACK");

    const EventBits_t ack_bits = xEventGroupWaitBits(
        s_ack_events, TELEMETRY_ACK_RECEIVED_BIT | TELEMETRY_ACK_DISCONNECTED_BIT,
        pdTRUE, pdFALSE, pdMS_TO_TICKS(CONFIG_GREENHOUSE_TELEMETRY_ACK_TIMEOUT_MS));
    bool ack_received = (ack_bits & TELEMETRY_ACK_RECEIVED_BIT) != 0;
    greenhouse_telemetry_transaction_state_t transaction_state;
    portENTER_CRITICAL(&s_ack_lock);
    if (s_transaction.state == GREENHOUSE_TELEMETRY_ACK_COMPLETED_DONE ||
        s_transaction.state == GREENHOUSE_TELEMETRY_ACK_COMPLETED_DROP) {
        ack_received = true;
    } else if (!ack_received) {
        const greenhouse_telemetry_transaction_state_t terminal_state =
            (ack_bits & TELEMETRY_ACK_DISCONNECTED_BIT) != 0
                ? GREENHOUSE_TELEMETRY_ACK_DISCONNECTED
                : GREENHOUSE_TELEMETRY_ACK_TIMED_OUT;
        (void)greenhouse_telemetry_transaction_end(&s_transaction, terminal_state);
    }
    transaction_state = s_transaction.state;
    portEXIT_CRITICAL(&s_ack_lock);

    if (!ack_received) {
        if (transaction_state == GREENHOUSE_TELEMETRY_ACK_DISCONNECTED) {
            ESP_LOGE(TAG, "MQTT disconnected while waiting for terminal Backend ACK");
            return ESP_ERR_INVALID_STATE;
        }
        ESP_LOGE(TAG, "Timed out waiting for terminal Backend ACK; broker PUBACK is not persistence confirmation");
        return ESP_ERR_TIMEOUT;
    }
    if (transaction_state == GREENHOUSE_TELEMETRY_ACK_COMPLETED_DROP) {
        ESP_LOGE(TAG, "Backend terminal ACK outcome: DROP (reason=%s, rejected=%d)",
                 s_ack_message.has_reason ? s_ack_message.reason : "unspecified",
                 s_ack_message.has_rejected ? s_ack_message.rejected_count : 0);
        return ESP_ERR_INVALID_RESPONSE;
    }
    ESP_LOGI(TAG, "Backend terminal ACK outcome: DONE");
    return ESP_OK;
}
