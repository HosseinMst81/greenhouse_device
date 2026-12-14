#include "greenhouse_sampling_schedule.h"

uint32_t greenhouse_sampling_advance_anchor(uint32_t previous_anchor,
                                             uint32_t now,
                                             uint32_t interval_ticks)
{
    if (interval_ticks == 0 || (uint32_t)(now - previous_anchor) >= interval_ticks) {
        return now;
    }
    return previous_anchor;
}
