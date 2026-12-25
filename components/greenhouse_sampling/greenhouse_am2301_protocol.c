#include "greenhouse_am2301.h"

#include <stdbool.h>
#include <stdint.h>

#define AM2301_RESPONSE_MIN_US 60U
#define AM2301_RESPONSE_MAX_US 110U
#define AM2301_DATA_LOW_MIN_US 30U
#define AM2301_DATA_LOW_MAX_US 90U
#define AM2301_DATA_HIGH_MIN_US 10U
#define AM2301_DATA_HIGH_MAX_US 110U
#define AM2301_DATA_BIT_THRESHOLD_US 50U

static bool pulse_duration_between(const greenhouse_am2301_pulse_t *pulse,
                                   uint16_t minimum,
                                   uint16_t maximum)
{
    return pulse != NULL && pulse->duration_us >= minimum &&
           pulse->duration_us <= maximum;
}

esp_err_t greenhouse_am2301_decode_pulses(
    const greenhouse_am2301_pulse_t *pulses,
    size_t pulse_count,
    double *temperature_c,
    double *humidity_percent)
{
    if (pulses == NULL || temperature_c == NULL || humidity_percent == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t data_start = SIZE_MAX;
    for (size_t index = 0; index + 1U < pulse_count; ++index) {
        if (pulses[index].level == 0U &&
            pulse_duration_between(&pulses[index], AM2301_RESPONSE_MIN_US,
                                   AM2301_RESPONSE_MAX_US) &&
            pulses[index + 1U].level == 1U &&
            pulse_duration_between(&pulses[index + 1U], AM2301_RESPONSE_MIN_US,
                                   AM2301_RESPONSE_MAX_US)) {
            data_start = index + 2U;
            break;
        }
    }

    if (data_start == SIZE_MAX || pulse_count - data_start < 40U * 2U) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    uint8_t frame[5] = {0};
    for (size_t bit_index = 0; bit_index < 40U; ++bit_index) {
        const greenhouse_am2301_pulse_t *low = &pulses[data_start + bit_index * 2U];
        const greenhouse_am2301_pulse_t *high = &pulses[data_start + bit_index * 2U + 1U];
        if (low->level != 0U || high->level != 1U ||
            !pulse_duration_between(low, AM2301_DATA_LOW_MIN_US, AM2301_DATA_LOW_MAX_US) ||
            !pulse_duration_between(high, AM2301_DATA_HIGH_MIN_US, AM2301_DATA_HIGH_MAX_US)) {
            return ESP_ERR_INVALID_RESPONSE;
        }

        const uint8_t bit = high->duration_us > AM2301_DATA_BIT_THRESHOLD_US ? 1U : 0U;
        frame[bit_index / 8U] = (uint8_t)((frame[bit_index / 8U] << 1U) | bit);
    }

    const uint8_t checksum = (uint8_t)(frame[0] + frame[1] + frame[2] + frame[3]);
    if (checksum != frame[4]) return ESP_ERR_INVALID_RESPONSE;

    const uint16_t humidity_raw = (uint16_t)(((uint16_t)frame[0] << 8U) | frame[1]);
    const uint16_t temperature_raw = (uint16_t)(((uint16_t)frame[2] << 8U) | frame[3]);
    const bool negative_temperature = (temperature_raw & 0x8000U) != 0U;
    const uint16_t temperature_magnitude = temperature_raw & 0x7FFFU;
    const double decoded_humidity = (double)humidity_raw / 10.0;
    const double decoded_temperature =
        (negative_temperature ? -1.0 : 1.0) * (double)temperature_magnitude / 10.0;

    if (decoded_humidity < 0.0 || decoded_humidity > 100.0 ||
        decoded_temperature < -40.0 || decoded_temperature > 80.0) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    *temperature_c = decoded_temperature;
    *humidity_percent = decoded_humidity;
    return ESP_OK;
}
