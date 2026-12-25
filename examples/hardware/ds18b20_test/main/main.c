#include "greenhouse_ds18b20.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define DS18B20_TEST_INTERVAL_MS 5000U

static const char *TAG = "DS18B20_TEST";

void app_main(void)
{
    greenhouse_ds18b20_handle_t sensor_bus = NULL;
    const gpio_num_t data_gpio = (gpio_num_t)CONFIG_GREENHOUSE_DS18B20_DATA_GPIO;
    ESP_LOGI(TAG, "Standalone physical DS18B20 test; no Wi-Fi, MQTT, backend or telemetry journal");
    ESP_LOGI(TAG, "Connect DS18B20 DATA to GPIO%d; use 3.3V power, common GND and external 4.7k pull-up",
             (int)data_gpio);

    esp_err_t error = greenhouse_ds18b20_init(data_gpio, &sensor_bus);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "DS18B20 bus initialization failed: %s (0x%x)",
                 esp_err_to_name(error), (unsigned int)error);
        return;
    }

    for (;;) {
        greenhouse_ds18b20_reading_t readings[GREENHOUSE_DS18B20_MAX_DEVICES] = {0};
        size_t count = 0;
        error = greenhouse_ds18b20_read_all(sensor_bus, readings,
                                             GREENHOUSE_DS18B20_MAX_DEVICES, &count);
        if (error == ESP_ERR_NOT_FOUND) {
            ESP_LOGW(TAG, "No DS18B20 device found on GPIO%d; check DATA, power, GND and pull-up",
                     (int)data_gpio);
        } else if (error != ESP_OK) {
            ESP_LOGE(TAG, "DS18B20 bus operation failed: %s (0x%x)",
                     esp_err_to_name(error), (unsigned int)error);
        } else {
            for (size_t i = 0; i < count; ++i) {
                if (readings[i].status == ESP_OK) {
                    ESP_LOGI(TAG, "ROM=%016llX substrate_temperature=%.2f C status=VALID",
                             (unsigned long long)readings[i].rom_address,
                             (double)readings[i].temperature_c);
                } else {
                    ESP_LOGW(TAG, "ROM=%016llX temperature unavailable: %s (0x%x)",
                             (unsigned long long)readings[i].rom_address,
                             esp_err_to_name(readings[i].status),
                             (unsigned int)readings[i].status);
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(DS18B20_TEST_INTERVAL_MS));
    }
}
