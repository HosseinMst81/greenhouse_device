
#include "esp_log.h"

#include "greenhouse_wifi.h"

static const char *TAG = "GREENHOUSE_MAIN";

void app_main(void)
{
    ESP_LOGI(TAG, "Smart Greenhouse Device Starting...");

    // Step 1: Initialize Wi-Fi
    ESP_ERROR_CHECK(
        greenhouse_wifi_init()
    );

    // Step 2: Start Wi-Fi
    ESP_ERROR_CHECK(
        greenhouse_wifi_start()
    );

    // Step 3: Scan nearby networks
    ESP_ERROR_CHECK(
        greenhouse_wifi_scan()
    );

    // Step 4: Begin connecting to the configured access point.
    ESP_ERROR_CHECK(
        greenhouse_wifi_connect()
    );

    // Step 5: Wait for DHCP to provide a usable IP address.
    ESP_ERROR_CHECK(greenhouse_wifi_wait_for_connection(30000));
    ESP_LOGI(TAG, "Wi-Fi setup completed; network connectivity is available");
}
