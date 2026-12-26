#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

typedef enum {
    GREENHOUSE_SENSOR_UNAVAILABLE,
    GREENHOUSE_SENSOR_VALID,
    GREENHOUSE_SENSOR_INVALID,
    GREENHOUSE_SENSOR_STALE,
} greenhouse_sensor_status_t;

typedef struct {
    const char *metric;
    const char *unit;
    double value;
    greenhouse_sensor_status_t status;
} greenhouse_sensor_reading_t;

typedef struct {
    greenhouse_sensor_reading_t readings[4];
    size_t count;
} greenhouse_sensor_batch_t;

typedef struct {
    const char *name;
    bool simulated;
    esp_err_t (*read_batch)(void *context, greenhouse_sensor_batch_t *batch);
    void *context;
} greenhouse_sensor_provider_t;

/** Return the configured provider, or NULL when no provider is enabled. */
const greenhouse_sensor_provider_t *greenhouse_sensor_provider_get(void);

/** Return the physical AM2301 provider when it is selected in Kconfig. */
const greenhouse_sensor_provider_t *greenhouse_am2301_sensor_provider_get(void);

/** Initialize AM2301 and the optional DS18B20 substrate probe. */
esp_err_t greenhouse_am2301_sensor_provider_init(void);

/** Validate the exact required metric set and finite, fresh, valid readings. */
bool greenhouse_sensor_batch_is_complete_and_valid(const greenhouse_sensor_batch_t *batch);
