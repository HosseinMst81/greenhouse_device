#include "greenhouse_mqtt.h"

uint32_t greenhouse_mqtt_reconnect_delay_ms(uint32_t base_delay_ms,
                                            uint32_t max_delay_ms,
                                            uint32_t attempt,
                                            uint32_t random_value)
{
    if (base_delay_ms == 0 || max_delay_ms < base_delay_ms || attempt == 0) {
        return 0;
    }

    uint32_t delay_ms = base_delay_ms;
    for (uint32_t retry = 1; retry < attempt && delay_ms < max_delay_ms; ++retry) {
        if (delay_ms > max_delay_ms / 2U) {
            delay_ms = max_delay_ms;
            break;
        }
        delay_ms *= 2U;
        if (delay_ms > max_delay_ms) {
            delay_ms = max_delay_ms;
        }
    }

    uint32_t jitter_limit = delay_ms / 4U;
    const uint32_t remaining_delay = max_delay_ms - delay_ms;
    if (jitter_limit > remaining_delay) {
        jitter_limit = remaining_delay;
    }
    const uint32_t jitter = jitter_limit == 0 ? 0 : random_value % (jitter_limit + 1U);
    return delay_ms + jitter;
}
