#include "greenhouse_sensor_provider.h"

#include <math.h>
#include <string.h>

bool greenhouse_sensor_batch_is_complete_and_valid(const greenhouse_sensor_batch_t *batch)
{
    static const char *required_metrics[] = {
        "temp_ambient_1", "humidity_ambient_1", "co2_level",
    };
    static const char *required_units[] = {"celsius", "percent", "ppm"};
    if (batch == NULL || batch->count != 3) return false;

    for (size_t required = 0; required < 3; ++required) {
        bool found = false;
        for (size_t index = 0; index < batch->count; ++index) {
            const greenhouse_sensor_reading_t *reading = &batch->readings[index];
            if (reading->metric == NULL || strcmp(reading->metric, required_metrics[required]) != 0) {
                continue;
            }
            if (found || reading->status != GREENHOUSE_SENSOR_VALID ||
                reading->unit == NULL || strcmp(reading->unit, required_units[required]) != 0 ||
                !isfinite(reading->value)) {
                return false;
            }
            found = true;
        }
        if (!found) return false;
    }
    return true;
}
