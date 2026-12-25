#include "greenhouse_sensor_provider.h"

#include <math.h>
#include <string.h>

bool greenhouse_sensor_batch_is_complete_and_valid(const greenhouse_sensor_batch_t *batch)
{
    if (batch == NULL || batch->count < 2U || batch->count > 3U) return false;

    bool has_temperature = false;
    bool has_humidity = false;
    bool has_co2 = false;
    for (size_t index = 0; index < batch->count; ++index) {
        const greenhouse_sensor_reading_t *reading = &batch->readings[index];
        if (reading->metric == NULL || reading->unit == NULL ||
            reading->status != GREENHOUSE_SENSOR_VALID || !isfinite(reading->value)) {
            return false;
        }

        bool *seen = NULL;
        const char *required_unit = NULL;
        if (strcmp(reading->metric, "temp_ambient_1") == 0) {
            seen = &has_temperature;
            required_unit = "celsius";
        } else if (strcmp(reading->metric, "humidity_ambient_1") == 0) {
            seen = &has_humidity;
            required_unit = "percent";
        } else if (strcmp(reading->metric, "co2_level") == 0) {
            seen = &has_co2;
            required_unit = "ppm";
        } else {
            return false;
        }

        if (*seen || strcmp(reading->unit, required_unit) != 0) return false;
        *seen = true;
    }

    /* AM2301 supplies temperature and humidity only; CO2 is optional. */
    return has_temperature && has_humidity &&
           (batch->count == 2U ? !has_co2 : has_co2);
}
