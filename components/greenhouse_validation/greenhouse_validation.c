#include "greenhouse_validation.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "greenhouse_mqtt.h"
#include "greenhouse_time.h"

static const char *TAG = "GREENHOUSE_VALIDATION";

esp_err_t greenhouse_validation_run(void)
{
    char topic[96];
    const int topic_length = snprintf(topic, sizeof(topic),
                                      "devices/%s/validation",
                                      CONFIG_GREENHOUSE_MQTT_DEVICE_ID);
    if (topic_length < 0 || (size_t)topic_length >= sizeof(topic)) {
        return ESP_ERR_INVALID_SIZE;
    }

    char reported_at[25];
    esp_err_t error = greenhouse_time_get_utc_timestamp(reported_at, sizeof(reported_at));
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Cannot construct validation message without valid UTC time");
        return error;
    }

    char payload[160];
    error = greenhouse_validation_build_message(reported_at, payload, sizeof(payload));
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Validation message construction failed: %s", esp_err_to_name(error));
        return error;
    }

    int message_id = -1;
    error = greenhouse_mqtt_publish(topic, payload, strlen(payload), 1, &message_id);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Validation publish failed: %s (0x%x)",
                 esp_err_to_name(error), (unsigned int)error);
        return error;
    }
    ESP_LOGI(TAG, "Published validation connectivity_check (qos=1, message_id=%d)",
             message_id);

    error = greenhouse_mqtt_wait_published(message_id,
                                            CONFIG_GREENHOUSE_MQTT_CONNECT_TIMEOUT_MS);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Validation publish did not receive MQTT PUBACK");
        return error;
    }
    ESP_LOGI(TAG, "Validation MQTT PUBACK received; waiting for Backend session invalidation");

    error = greenhouse_mqtt_wait_disconnected(
        CONFIG_GREENHOUSE_MQTT_VALIDATION_DISCONNECT_TIMEOUT_MS);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Validation outcome was not confirmed by the expected session disconnect");
        return error;
    }
    ESP_LOGI(TAG, "Validation session disconnected; reconnecting with the provisioned Device identity");

    error = greenhouse_mqtt_reconnect_bounded();
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Operational MQTT reconnect failed after bounded retries");
        return error;
    }
    ESP_LOGI(TAG, "MQTT session re-established; operational topic authorization will be checked by subscription");
    return ESP_OK;
}
