#include "esp_log.h"

#include "greenhouse_http.h"
#include "greenhouse_mqtt.h"
#include "greenhouse_telemetry.h"
#include "greenhouse_time.h"
#include "greenhouse_wifi.h"
#include "greenhouse_validation.h"

static const char *TAG = "GREENHOUSE_MAIN";

void app_main(void)
{
    ESP_LOGI(TAG, "Smart Greenhouse Device Starting...");

    ESP_ERROR_CHECK(greenhouse_mqtt_validate_local_config());
    const esp_err_t queue_error = greenhouse_telemetry_prepare();
    if (queue_error != ESP_OK) {
        ESP_LOGE(TAG, "Persistent telemetry queue could not be recovered: %s (0x%x)",
                 esp_err_to_name(queue_error), (unsigned int)queue_error);
        return;
    }

    ESP_ERROR_CHECK(greenhouse_wifi_init());
    ESP_ERROR_CHECK(greenhouse_wifi_start());
    ESP_ERROR_CHECK(greenhouse_wifi_scan());
    ESP_ERROR_CHECK(greenhouse_wifi_connect());

    const esp_err_t wifi_error = greenhouse_wifi_wait_for_connection(30000);
    if (wifi_error == ESP_OK) {
        ESP_LOGI(TAG, "Wi-Fi setup completed; network connectivity is available");
    } else {
        ESP_LOGW(TAG, "Wi-Fi is unavailable: %s (0x%x); persisted telemetry remains queued",
                 esp_err_to_name(wifi_error), (unsigned int)wifi_error);
    }

    const esp_err_t time_error = greenhouse_time_sync_utc();
    if (time_error != ESP_OK) {
        ESP_LOGW(TAG, "UTC time synchronization failed; existing queued packets can still be delivered: %s",
                 esp_err_to_name(time_error));
    }

    if (time_error == ESP_OK && wifi_error == ESP_OK) {
        const esp_err_t health_error = greenhouse_http_get("/livez");
        if (health_error != ESP_OK) {
            ESP_LOGE(TAG, "Backend health check failed: %s (0x%x)",
                     esp_err_to_name(health_error), (unsigned int)health_error);
        }
    }

    ESP_ERROR_CHECK(greenhouse_mqtt_init());
    ESP_ERROR_CHECK(greenhouse_mqtt_start());
    const esp_err_t connection_error = greenhouse_mqtt_wait_connected(
        CONFIG_GREENHOUSE_MQTT_CONNECT_TIMEOUT_MS);
    if (connection_error == ESP_OK) {
        ESP_LOGI(TAG, "Initial MQTT connection established");
        if (time_error == ESP_OK) {
            const esp_err_t validation_error = greenhouse_validation_run();
            if (validation_error != ESP_OK) {
                ESP_LOGW(TAG, "Initial commissioning validation did not complete: %s (0x%x); durable queue remains active",
                         esp_err_to_name(validation_error), (unsigned int)validation_error);
            }
        }
    } else {
        ESP_LOGW(TAG, "Initial MQTT connection unavailable: %s (0x%x); telemetry will queue locally and retry",
                 esp_err_to_name(connection_error), (unsigned int)connection_error);
    }

    const esp_err_t telemetry_start_error = greenhouse_telemetry_start();
    if (telemetry_start_error != ESP_OK) {
        ESP_LOGE(TAG, "Durable telemetry service failed to start: %s (0x%x)",
                 esp_err_to_name(telemetry_start_error), (unsigned int)telemetry_start_error);
        greenhouse_mqtt_stop();
        return;
    }

    if (time_error == ESP_OK) {
        const esp_err_t telemetry_error = greenhouse_telemetry_send_test_batch();
        if (telemetry_error != ESP_OK) {
            ESP_LOGE(TAG, "Demo telemetry batch was not persisted: %s (0x%x)",
                     esp_err_to_name(telemetry_error), (unsigned int)telemetry_error);
        } else {
            ESP_LOGI(TAG, "Demo telemetry batch is durably queued; background delivery continues");
        }
    }
}
