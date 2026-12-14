#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "greenhouse_sensor_provider.h"

int main(void)
{
    const greenhouse_sensor_provider_t *provider = greenhouse_sensor_provider_get();
#if CONFIG_GREENHOUSE_TELEMETRY_ENABLE_SIMULATED_SENSORS
    assert(provider != NULL);
    assert(provider->simulated);
    assert(strcmp(provider->name, "SYNTHETIC_DEVELOPMENT") == 0);
    greenhouse_sensor_batch_t previous = {0};
    greenhouse_sensor_batch_t current = {0};
    assert(provider->read_batch(provider->context, &previous) == ESP_OK);
    assert(greenhouse_sensor_batch_is_complete_and_valid(&previous));
    bool temperature_changed = false;
    bool humidity_changed = false;
    bool co2_changed = false;
    for (unsigned int cycle = 0; cycle < 45; ++cycle) {
        assert(provider->read_batch(provider->context, &current) == ESP_OK);
        assert(greenhouse_sensor_batch_is_complete_and_valid(&current));
        assert(strcmp(current.readings[0].metric, "temp_ambient_1") == 0);
        assert(strcmp(current.readings[1].metric, "humidity_ambient_1") == 0);
        assert(strcmp(current.readings[2].metric, "co2_level") == 0);
        assert(current.readings[0].value >= 21.0 && current.readings[0].value <= 23.0);
        assert(current.readings[1].value >= 88.0 && current.readings[1].value <= 92.0);
        assert(current.readings[2].value >= 800.0 && current.readings[2].value <= 1200.0);
        assert(current.readings[0].value != previous.readings[0].value ||
               current.readings[1].value != previous.readings[1].value ||
               current.readings[2].value != previous.readings[2].value);
        assert(current.readings[0].value - previous.readings[0].value <= 0.051);
        assert(previous.readings[0].value - current.readings[0].value <= 0.051);
        assert(current.readings[1].value - previous.readings[1].value <= 0.101);
        assert(previous.readings[1].value - current.readings[1].value <= 0.101);
        assert(current.readings[2].value - previous.readings[2].value <= 10.01);
        assert(previous.readings[2].value - current.readings[2].value <= 10.01);
        temperature_changed |= current.readings[0].value != previous.readings[0].value;
        humidity_changed |= current.readings[1].value != previous.readings[1].value;
        co2_changed |= current.readings[2].value != previous.readings[2].value;
        previous = current;
    }
    assert(temperature_changed && humidity_changed && co2_changed);
    puts("PASS: synthetic provider emits complete bounded batches with gradual non-constant values");
#else
    assert(provider == NULL);
    puts("PASS: simulated provider is unavailable when its Kconfig option is disabled");
#endif
    return 0;
}
