#include "esp_log.h"
#include "esp_app_desc.h"

#include "greenhouse_http.h"
#include "greenhouse_mqtt.h"
#include "greenhouse_telemetry.h"
#include "greenhouse_sampling.h"
#include "greenhouse_time.h"
#include "greenhouse_wifi.h"
#include "greenhouse_validation.h"
#include "greenhouse_gpio_output.h"

static const char *TAG = "GREENHOUSE_MAIN";

void app_main(void)
{
    const esp_err_t gpio_error = greenhouse_gpio_output_init();
    if (gpio_error != ESP_OK) {
        ESP_LOGE(TAG, "GPIO output initialization failed: %s (0x%x); startup stopped with output disabled",
                 esp_err_to_name(gpio_error), (unsigned int)gpio_error);
        return;
    }
    ESP_LOGI(TAG, "Smart Greenhouse Device Starting...");
    const esp_app_desc_t *app = esp_app_get_description();
    if (app != NULL) {
        ESP_LOGI(TAG, "Firmware build: project=%s version=%s built=%s %s idf=%s",
                 app->project_name, app->version, app->date, app->time, app->idf_ver);
    }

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
        ESP_LOGW(TAG, "UTC time synchronization failed; queued telemetry remains paused until trusted time is available: %s",
                 esp_err_to_name(time_error));
        const esp_err_t retry_error = greenhouse_time_start_sync_retry_task();
        if (retry_error != ESP_OK) {
            ESP_LOGE(TAG, "Unable to start runtime SNTP retry task: %s (0x%x)",
                     esp_err_to_name(retry_error), (unsigned int)retry_error);
        }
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
#if CONFIG_GREENHOUSE_MQTT_RUN_COMMISSIONING_VALIDATION
            const esp_err_t validation_error = greenhouse_validation_run();
            if (validation_error != ESP_OK) {
                ESP_LOGW(TAG, "Initial commissioning validation did not complete: %s (0x%x); durable queue remains active",
                         esp_err_to_name(validation_error), (unsigned int)validation_error);
            }
#else
            ESP_LOGI(TAG, "Commissioning validation skipped: operational Device credential selected");
#endif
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

    const esp_err_t sampling_start_error = greenhouse_sampling_start();
    if (sampling_start_error != ESP_OK) {
        ESP_LOGE(TAG, "Periodic telemetry acquisition failed to start: %s (0x%x)",
                 esp_err_to_name(sampling_start_error), (unsigned int)sampling_start_error);
    }

    ESP_LOGI(TAG, "Telemetry delivery service startup completed: sampling_interval=%u seconds provider_selection=%s",
             (unsigned int)CONFIG_GREENHOUSE_TELEMETRY_SAMPLE_INTERVAL_SECONDS,
#if CONFIG_GREENHOUSE_TELEMETRY_ENABLE_SIMULATED_SENSORS
             "synthetic-development"
#elif CONFIG_GREENHOUSE_SENSOR_PROVIDER_PHYSICAL
             "physical-reserved-not-implemented"
#else
             "none"
#endif
    );
}
