#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    uint16_t duration_us;
    uint8_t level;
} greenhouse_am2301_pulse_t;

/** Decode the AM2301/DHT21 response pulses into temperature and humidity. */
esp_err_t greenhouse_am2301_decode_pulses(
    const greenhouse_am2301_pulse_t *pulses,
    size_t pulse_count,
    double *temperature_c,
    double *humidity_percent);

/** Initialize the RMT receiver and configured AM2301 data GPIO. */
esp_err_t greenhouse_am2301_init(void);

/** Acquire one checksum-validated physical reading from the AM2301. */
esp_err_t greenhouse_am2301_read(double *temperature_c, double *humidity_percent);
