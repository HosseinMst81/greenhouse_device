#include "greenhouse_sensor_provider.h"

#include "greenhouse_am2301.h"
#include "sdkconfig.h"

#if CONFIG_GREENHOUSE_SENSOR_PROVIDER_PHYSICAL
static esp_err_t am2301_read_batch(void *context, greenhouse_sensor_batch_t *batch)
{
    (void)context;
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
    return ESP_OK;
}

static const greenhouse_sensor_provider_t s_am2301_provider = {
    .name = "AM2301_DHT21_PHYSICAL",
    .simulated = false,
    .read_batch = am2301_read_batch,
    .context = NULL,
};
#endif

const greenhouse_sensor_provider_t *greenhouse_am2301_sensor_provider_get(void)
{
#if CONFIG_GREENHOUSE_SENSOR_PROVIDER_PHYSICAL
    return &s_am2301_provider;
#else
    return NULL;
#endif
}
