#include <assert.h>
#include <math.h>
#include <stdio.h>

#include "greenhouse_sensor_provider.h"

static greenhouse_sensor_batch_t valid_batch(void)
{
    return (greenhouse_sensor_batch_t){
        .readings = {
            {"temp_ambient_1", "celsius", 24.5, GREENHOUSE_SENSOR_VALID},
            {"humidity_ambient_1", "percent", 50.0, GREENHOUSE_SENSOR_VALID},
            {"co2_level", "ppm", 600.0, GREENHOUSE_SENSOR_VALID},
        },
        .count = 3,
    };
}

static void test_complete_batch_and_metric_order(void)
{
    greenhouse_sensor_batch_t batch = valid_batch();
    assert(greenhouse_sensor_batch_is_complete_and_valid(&batch));
    batch = (greenhouse_sensor_batch_t){
        .readings = {batch.readings[2], batch.readings[0], batch.readings[1]},
        .count = 3,
    };
    assert(greenhouse_sensor_batch_is_complete_and_valid(&batch));
}

static void test_missing_duplicate_and_wrong_unit(void)
{
    greenhouse_sensor_batch_t batch = valid_batch();
    batch.count = 1;
    assert(!greenhouse_sensor_batch_is_complete_and_valid(&batch));
    batch = valid_batch();
    batch.count = 2;
    assert(greenhouse_sensor_batch_is_complete_and_valid(&batch));
    batch = valid_batch();
    batch.readings[2].metric = "temp_ambient_1";
    assert(!greenhouse_sensor_batch_is_complete_and_valid(&batch));
    batch = valid_batch();
    batch.readings[1].unit = "celsius";
    assert(!greenhouse_sensor_batch_is_complete_and_valid(&batch));
}

static void test_sensor_failure_states_and_non_finite_values(void)
{
    const greenhouse_sensor_status_t failures[] = {
        GREENHOUSE_SENSOR_UNAVAILABLE,
        GREENHOUSE_SENSOR_INVALID,
        GREENHOUSE_SENSOR_STALE,
    };
    for (size_t index = 0; index < sizeof(failures) / sizeof(failures[0]); ++index) {
        greenhouse_sensor_batch_t batch = valid_batch();
        batch.readings[1].status = failures[index];
        assert(!greenhouse_sensor_batch_is_complete_and_valid(&batch));
    }
    greenhouse_sensor_batch_t zero_initialized = {0};
    zero_initialized.count = 3;
    zero_initialized.readings[0].metric = "temp_ambient_1";
    zero_initialized.readings[0].unit = "celsius";
    zero_initialized.readings[1].metric = "humidity_ambient_1";
    zero_initialized.readings[1].unit = "percent";
    zero_initialized.readings[2].metric = "co2_level";
    zero_initialized.readings[2].unit = "ppm";
    assert(!greenhouse_sensor_batch_is_complete_and_valid(&zero_initialized));
    greenhouse_sensor_batch_t batch = valid_batch();
    batch.readings[0].value = NAN;
    assert(!greenhouse_sensor_batch_is_complete_and_valid(&batch));
    batch = valid_batch();
    batch.readings[0].value = INFINITY;
    assert(!greenhouse_sensor_batch_is_complete_and_valid(&batch));
    batch = (greenhouse_sensor_batch_t){
        .readings = {
            {"temp_ambient_1", "celsius", 24.5, GREENHOUSE_SENSOR_VALID},
            {"co2_level", "ppm", 600.0, GREENHOUSE_SENSOR_VALID},
        },
        .count = 2,
    };
    assert(!greenhouse_sensor_batch_is_complete_and_valid(&batch));
    assert(!greenhouse_sensor_batch_is_complete_and_valid(NULL));
}

static void test_optional_substrate_temperature(void)
{
    greenhouse_sensor_batch_t batch = {
        .readings = {
            {"temp_ambient_1", "celsius", 24.5, GREENHOUSE_SENSOR_VALID},
            {"humidity_ambient_1", "percent", 50.0, GREENHOUSE_SENSOR_VALID},
            {"temp_probe_1", "celsius", 18.25, GREENHOUSE_SENSOR_VALID},
        },
        .count = 3,
    };
    assert(greenhouse_sensor_batch_is_complete_and_valid(&batch));

    batch.readings[3] = (greenhouse_sensor_reading_t){
        "co2_level", "ppm", 600.0, GREENHOUSE_SENSOR_VALID,
    };
    batch.count = 4;
    assert(greenhouse_sensor_batch_is_complete_and_valid(&batch));

    batch.readings[2].unit = "percent";
    assert(!greenhouse_sensor_batch_is_complete_and_valid(&batch));
    batch.readings[2].unit = "celsius";
    batch.readings[2].status = GREENHOUSE_SENSOR_INVALID;
    assert(!greenhouse_sensor_batch_is_complete_and_valid(&batch));
    batch.readings[2].status = GREENHOUSE_SENSOR_VALID;
    batch.readings[3].metric = "temp_probe_1";
    assert(!greenhouse_sensor_batch_is_complete_and_valid(&batch));
}

int main(void)
{
    test_complete_batch_and_metric_order();
    test_missing_duplicate_and_wrong_unit();
    test_sensor_failure_states_and_non_finite_values();
    test_optional_substrate_temperature();
    puts("PASS: ambient-required batches with optional CO2 and DS18B20 substrate temperature, unique metrics, units, status and finite values");
    return 0;
}
