#include "greenhouse_wifi_internal.h"

#include <stdbool.h>
#include <string.h>

#include "esp_log.h"

static const char *TAG = "GREENHOUSE_WIFI";

static bool is_hex_password(const char *password, size_t length)
{
    if (length != 64) {
        return false;
    }

    for (size_t i = 0; i < length; ++i) {
        const char character = password[i];
        if (!((character >= '0' && character <= '9') ||
              (character >= 'a' && character <= 'f') ||
              (character >= 'A' && character <= 'F'))) {
            return false;
        }
    }

    return true;
}

esp_err_t greenhouse_wifi_load_config(wifi_config_t *config)
{
    if (config == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const char *ssid = CONFIG_GREENHOUSE_WIFI_SSID;
    const char *password = CONFIG_GREENHOUSE_WIFI_PASSWORD;
    const size_t ssid_length = strlen(ssid);
    const size_t password_length = strlen(password);

    if (ssid_length == 0 || ssid_length > sizeof(config->sta.ssid)) {
        ESP_LOGE(TAG, "Invalid Wi-Fi SSID length: %u (expected 1-32 bytes)",
                 (unsigned int)ssid_length);
        return ESP_ERR_INVALID_ARG;
    }

    if (password_length > 0 &&
        (password_length < 8 || password_length > 64 ||
         (password_length == 64 && !is_hex_password(password, password_length)))) {
        ESP_LOGE(TAG, "Invalid Wi-Fi password length or format");
        return ESP_ERR_INVALID_ARG;
    }

    memset(config, 0, sizeof(*config));
    memcpy(config->sta.ssid, ssid, ssid_length);
    memcpy(config->sta.password, password, password_length);
    config->sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    config->sta.failure_retry_cnt = 3;

    ESP_LOGI(TAG, "Configured station SSID: %s", ssid);
    ESP_LOGI(TAG, "Station password: %s", password_length == 0 ? "not configured (open network)" : "configured");
    return ESP_OK;
}
