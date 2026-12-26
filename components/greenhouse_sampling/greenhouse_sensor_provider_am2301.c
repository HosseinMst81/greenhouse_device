#include "greenhouse_sensor_provider.h"

#include "greenhouse_am2301.h"
#include "greenhouse_ds18b20.h"
#include "esp_log.h"
#include <math.h>
#include "sdkconfig.h"

#if CONFIG_GREENHOUSE_SENSOR_PROVIDER_PHYSICAL
static const char *TAG = "GREENHOUSE_SENSOR_PROVIDER";

typedef struct {
    greenhouse_ds18b20_handle_t ds18b20;
} am2301_provider_context_t;

static am2301_provider_context_t s_context;

static esp_err_t am2301_read_batch(void *context, greenhouse_sensor_batch_t *batch)
{
    if (batch == NULL) return ESP_ERR_INVALID_ARG;

    double temperature_c = 0.0;
    double humidity_percent = 0.0;
    const esp_err_t error = greenhouse_am2301_read(&temperature_c, &humidity_percent);
    if (error != ESP_OK) return error;

    *batch = (greenhouse_sensor_batch_t){
        .readings = {
            {"temp_ambient_1", "celsius", temperature_c, GREENHOUSE_SENSOR_VALID},
            {"humidity_ambient_1", "percent", humidity_percent, GREENHOUSE_SENSOR_VALID},
        },
        .count = 2,
    };

    const am2301_provider_context_t *provider_context = context;
    if (provider_context == NULL || provider_context->ds18b20 == NULL) return ESP_OK;

    greenhouse_ds18b20_reading_t probe_readings[GREENHOUSE_DS18B20_MAX_DEVICES] = {0};
    size_t probe_count = 0;
    const esp_err_t probe_error = greenhouse_ds18b20_read_all(
        provider_context->ds18b20, probe_readings,
        GREENHOUSE_DS18B20_MAX_DEVICES, &probe_count);
    if (probe_error != ESP_OK) {
        ESP_LOGW(TAG, "Optional DS18B20 probe read unavailable: %s; retaining AM2301 readings",
                 esp_err_to_name(probe_error));
        return ESP_OK;
    }
    if (probe_count != 1U) {
        ESP_LOGW(TAG, "Expected one DS18B20 substrate probe, found %u; omitting temp_probe_1 to avoid ambiguous sensor identity",
                 (unsigned int)probe_count);
        return ESP_OK;
    }
    if (probe_readings[0].status != ESP_OK) {
        ESP_LOGW(TAG, "DS18B20 ROM=%016llX reading rejected: %s; retaining AM2301 readings",
                 (unsigned long long)probe_readings[0].rom_address,
                 esp_err_to_name(probe_readings[0].status));
        return ESP_OK;
    }
    const float probe_temperature_c = probe_readings[0].temperature_c;
    if (!isfinite(probe_temperature_c) || probe_temperature_c < -55.0f ||
        probe_temperature_c > 125.0f || probe_temperature_c == 85.0f) {
        ESP_LOGW(TAG, "DS18B20 ROM=%016llX returned invalid temperature=%.2fC; retaining AM2301 readings",
                 (unsigned long long)probe_readings[0].rom_address,
                 (double)probe_temperature_c);
        return ESP_OK;
    }

    batch->readings[batch->count++] = (greenhouse_sensor_reading_t){
        "temp_probe_1", "celsius", probe_temperature_c,
        GREENHOUSE_SENSOR_VALID,
    };
    ESP_LOGI(TAG, "DS18B20 substrate probe ROM=%016llX temperature=%.2fC status=VALID",
             (unsigned long long)probe_readings[0].rom_address,
             (double)probe_temperature_c);
    return ESP_OK;
}

static greenhouse_sensor_provider_t s_am2301_provider = {
    .name = "AM2301_DHT21_PLUS_DS18B20_PHYSICAL",
    .simulated = false,
    .read_batch = am2301_read_batch,
    .context = &s_context,
};
#endif

esp_err_t greenhouse_am2301_sensor_provider_init(void)
{
#if CONFIG_GREENHOUSE_SENSOR_PROVIDER_PHYSICAL
    esp_err_t error = greenhouse_am2301_init();
    if (error != ESP_OK) return error;

    error = greenhouse_ds18b20_init(
        (gpio_num_t)CONFIG_GREENHOUSE_DS18B20_DATA_GPIO, &s_context.ds18b20);
    if (error != ESP_OK) {
        s_context.ds18b20 = NULL;
        ESP_LOGW(TAG, "Optional DS18B20 bus initialization failed on GPIO%d: %s; AM2301 acquisition remains enabled",
                 CONFIG_GREENHOUSE_DS18B20_DATA_GPIO, esp_err_to_name(error));
        return ESP_OK;
    }
    ESP_LOGI(TAG, "Optional DS18B20 substrate probe enabled on GPIO%d",
             CONFIG_GREENHOUSE_DS18B20_DATA_GPIO);
    return ESP_OK;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

const greenhouse_sensor_provider_t *greenhouse_am2301_sensor_provider_get(void)
{
#if CONFIG_GREENHOUSE_SENSOR_PROVIDER_PHYSICAL
    return &s_am2301_provider;
#else
    return NULL;
#endif
}
