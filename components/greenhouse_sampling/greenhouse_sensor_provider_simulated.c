#include "greenhouse_sensor_provider.h"

#include "sdkconfig.h"

#if CONFIG_GREENHOUSE_TELEMETRY_ENABLE_SIMULATED_SENSORS
static esp_err_t simulated_read_batch(void *context, greenhouse_sensor_batch_t *batch)
{
    (void)context;
    if (batch == NULL) return ESP_ERR_INVALID_ARG;

    *batch = (greenhouse_sensor_batch_t){
        .readings = {
            {"temp_ambient_1", "celsius", 24.5, GREENHOUSE_SENSOR_VALID},
            {"humidity_ambient_1", "percent", 50.0, GREENHOUSE_SENSOR_VALID},
            {"co2_level", "ppm", 600.0, GREENHOUSE_SENSOR_VALID},
        },
        .count = 3,
    };
    return ESP_OK;
}

static const greenhouse_sensor_provider_t s_provider = {
    .name = "DETERMINISTIC_SIMULATION",
    .simulated = true,
    .read_batch = simulated_read_batch,
    .context = NULL,
};
#endif

const greenhouse_sensor_provider_t *greenhouse_sensor_provider_get(void)
{
#if CONFIG_GREENHOUSE_TELEMETRY_ENABLE_SIMULATED_SENSORS
    return &s_provider;
#else
    return NULL;
#endif
}
