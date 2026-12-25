#include "greenhouse_sensor_provider.h"

#include <stdint.h>

#include "sdkconfig.h"

#if CONFIG_GREENHOUSE_TELEMETRY_ENABLE_SIMULATED_SENSORS
typedef struct {
    uint32_t sample_index;
} synthetic_provider_context_t;

static synthetic_provider_context_t s_context;

/* A bounded triangle wave changes by one small step on each acquisition. */
static int32_t gradual_offset(uint32_t sample_index, uint32_t half_period)
{
    const uint32_t phase = sample_index % (half_period * 2U);
    const uint32_t rising = phase <= half_period ? phase : half_period * 2U - phase;
    return (int32_t)rising - (int32_t)half_period;
}

static esp_err_t simulated_read_batch(void *context, greenhouse_sensor_batch_t *batch)
{
    synthetic_provider_context_t *state = context;
    if (state == NULL || batch == NULL) return ESP_ERR_INVALID_ARG;

    const int32_t variation = gradual_offset(state->sample_index++, 20U);
    const double temperature_c = 22.0 + (double)variation * 0.05;
    const double humidity_percent = 90.0 + (double)variation * 0.10;
    const double co2_ppm = 1000.0 + (double)variation * 10.0;

    *batch = (greenhouse_sensor_batch_t){
        .readings = {
            {"temp_ambient_1", "celsius", temperature_c, GREENHOUSE_SENSOR_VALID},
            {"humidity_ambient_1", "percent", humidity_percent, GREENHOUSE_SENSOR_VALID},
            {"co2_level", "ppm", co2_ppm, GREENHOUSE_SENSOR_VALID},
        },
        .count = 3,
    };
    return ESP_OK;
}

static const greenhouse_sensor_provider_t s_provider = {
    .name = "SYNTHETIC_DEVELOPMENT",
    .simulated = true,
    .read_batch = simulated_read_batch,
    .context = &s_context,
};
#endif

const greenhouse_sensor_provider_t *greenhouse_sensor_provider_get(void)
{
#if CONFIG_GREENHOUSE_TELEMETRY_ENABLE_SIMULATED_SENSORS
    return &s_provider;
#elif CONFIG_GREENHOUSE_SENSOR_PROVIDER_PHYSICAL
    return greenhouse_am2301_sensor_provider_get();
#else
    return NULL;
#endif
}
