#include "esp_log.h"

#include "greenhouse_http.h"
#include "greenhouse_wifi.h"

static const char *TAG = "GREENHOUSE_MAIN";

void app_main(void)
{
    ESP_LOGI(TAG, "Smart Greenhouse Device Starting...");

    ESP_ERROR_CHECK(greenhouse_wifi_init());
    ESP_ERROR_CHECK(greenhouse_wifi_start());
    ESP_ERROR_CHECK(greenhouse_wifi_scan());
    ESP_ERROR_CHECK(greenhouse_wifi_connect());

    // DHCP readiness is the gate for all backend communication.
    ESP_ERROR_CHECK(greenhouse_wifi_wait_for_connection(30000));
    ESP_LOGI(TAG, "Wi-Fi setup completed; network connectivity is available");

    const esp_err_t http_error = greenhouse_http_get("/livez");
    if (http_error != ESP_OK) {
        ESP_LOGE(TAG, "Backend health check failed: %s (0x%x)",
                 esp_err_to_name(http_error), (unsigned int)http_error);
    }
}
