#include <assert.h>
#include <math.h>
#include <stdio.h>

#include "greenhouse_am2301.h"

static size_t append_byte(greenhouse_am2301_pulse_t *pulses,
                          size_t offset,
                          uint8_t value)
{
    for (int bit = 7; bit >= 0; --bit) {
        pulses[offset++] = (greenhouse_am2301_pulse_t){50U, 0U};
        pulses[offset++] = (greenhouse_am2301_pulse_t){
            (uint16_t)(((value >> bit) & 1U) != 0U ? 70U : 28U), 1U,
        };
    }
    return offset;
}

static size_t build_frame(greenhouse_am2301_pulse_t *pulses,
                          const uint8_t frame[5])
{
    size_t offset = 0;
    pulses[offset++] = (greenhouse_am2301_pulse_t){1200U, 0U};
    pulses[offset++] = (greenhouse_am2301_pulse_t){30U, 1U};
    pulses[offset++] = (greenhouse_am2301_pulse_t){80U, 0U};
    pulses[offset++] = (greenhouse_am2301_pulse_t){80U, 1U};
    for (size_t index = 0; index < 5U; ++index) {
        offset = append_byte(pulses, offset, frame[index]);
    }
    return offset;
}

static void test_positive_temperature_frame(void)
{
    const uint8_t frame[5] = {0x02U, 0xA6U, 0x00U, 0xEAU, 0x92U};
    greenhouse_am2301_pulse_t pulses[84];
    const size_t count = build_frame(pulses, frame);
    double temperature = 0.0;
    double humidity = 0.0;

    assert(greenhouse_am2301_decode_pulses(pulses, count, &temperature, &humidity) == ESP_OK);
    assert(fabs(temperature - 23.4) < 0.001);
    assert(fabs(humidity - 67.8) < 0.001);
}

static void test_negative_temperature_frame(void)
{
    const uint8_t frame[5] = {0x02U, 0xA6U, 0x80U, 0x36U, 0x5EU};
    greenhouse_am2301_pulse_t pulses[84];
    const size_t count = build_frame(pulses, frame);
    double temperature = 0.0;
    double humidity = 0.0;

    assert(greenhouse_am2301_decode_pulses(pulses, count, &temperature, &humidity) == ESP_OK);
    assert(fabs(temperature + 5.4) < 0.001);
    assert(fabs(humidity - 67.8) < 0.001);
}

static void test_bad_checksum_and_truncated_frame(void)
{
    const uint8_t frame[5] = {0x02U, 0xA6U, 0x00U, 0xEAU, 0x93U};
    greenhouse_am2301_pulse_t pulses[84];
    const size_t count = build_frame(pulses, frame);
    double temperature = 0.0;
    double humidity = 0.0;

    assert(greenhouse_am2301_decode_pulses(pulses, count, &temperature, &humidity) ==
           ESP_ERR_INVALID_RESPONSE);
    assert(greenhouse_am2301_decode_pulses(pulses, 12U, &temperature, &humidity) ==
           ESP_ERR_INVALID_RESPONSE);
    assert(greenhouse_am2301_decode_pulses(NULL, count, &temperature, &humidity) ==
           ESP_ERR_INVALID_ARG);
}

int main(void)
{
    test_positive_temperature_frame();
    test_negative_temperature_frame();
    test_bad_checksum_and_truncated_frame();
    puts("PASS: AM2301 pulse framing, positive/negative temperature and checksum validation");
    return 0;
}
