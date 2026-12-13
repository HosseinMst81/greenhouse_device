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
    assert(strcmp(provider->name, "DETERMINISTIC_SIMULATION") == 0);
    greenhouse_sensor_batch_t batch = {0};
    assert(provider->read_batch(provider->context, &batch) == ESP_OK);
    assert(greenhouse_sensor_batch_is_complete_and_valid(&batch));
    assert(batch.readings[0].value == 24.5);
    assert(batch.readings[1].value == 50.0);
    assert(batch.readings[2].value == 600.0);
    puts("PASS: explicitly enabled deterministic simulation provider");
#else
    assert(provider == NULL);
    puts("PASS: simulated provider is unavailable when its Kconfig option is disabled");
#endif
    return 0;
}
