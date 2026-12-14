#pragma once

#include <stdint.h>

/** Keep the previous phase when on time; re-anchor after a missed period. */
uint32_t greenhouse_sampling_advance_anchor(uint32_t previous_anchor,
                                             uint32_t now,
                                             uint32_t interval_ticks);
