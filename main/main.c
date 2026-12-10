#include "esp_log.h"

#include "greenhouse_http.h"
#include "greenhouse_telemetry.h"
#include "greenhouse_time.h"
#include "greenhouse_wifi.h"

static const char *TAG = "GREENHOUSE_MAIN";

void app_main(void)
{
    ESP_LOGI(TAG, "Smart Greenhouse Device Starting...");

    ESP_ERROR_CHECK(greenhouse_wifi_init());
    ESP_ERROR_CHECK(greenhouse_wifi_start());
    ESP_ERROR_CHECK(greenhouse_wifi_scan());
    ESP_ERROR_CHECK(greenhouse_wifi_connect());

    ESP_ERROR_CHECK(greenhouse_wifi_wait_for_connection(30000));
    ESP_LOGI(TAG, "Wi-Fi setup completed; network connectivity is available");

    const esp_err_t health_error = greenhouse_http_get("/livez");
    if (health_error != ESP_OK) {
        ESP_LOGE(TAG, "Backend health check failed: %s (0x%x)",
                 esp_err_to_name(health_error), (unsigned int)health_error);
    }

    const esp_err_t time_error = greenhouse_time_sync_utc();
    if (time_error != ESP_OK) {
        ESP_LOGE(TAG, "UTC time synchronization failed; telemetry will not be sent");
        return;
    }

    const esp_err_t telemetry_error = greenhouse_telemetry_send_test_measurements();
    if (telemetry_error != ESP_OK) {
        ESP_LOGE(TAG, "Telemetry test completed with failures: %s (0x%x)",
                 esp_err_to_name(telemetry_error), (unsigned int)telemetry_error);
        return;
    }

    ESP_LOGI(TAG, "All telemetry test measurements were accepted for processing");
}
