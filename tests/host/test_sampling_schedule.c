#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "greenhouse_sampling_schedule.h"

static void test_interval_and_no_drift(void)
{
    const uint32_t interval = 60000;
    uint32_t anchor = 1000;
    assert(greenhouse_sampling_advance_anchor(anchor, 11000, interval) == anchor);
    anchor += interval;
    assert(anchor == 61000);
    assert(greenhouse_sampling_advance_anchor(anchor, 61000, interval) == anchor);
    anchor += interval;
    assert(anchor == 121000);
}

static void test_delayed_cycle_skips_catch_up(void)
{
    const uint32_t interval = 15000;
    const uint32_t anchor = 1000;
    const uint32_t delayed_now = 51000;
    const uint32_t next_anchor = greenhouse_sampling_advance_anchor(
        anchor, delayed_now, interval);
    assert(next_anchor == delayed_now);
    assert(next_anchor + interval == 66000);
}

static void test_tick_wraparound(void)
{
    const uint32_t anchor = UINT32_MAX - 5000U;
    const uint32_t now = 4000U;
    assert(greenhouse_sampling_advance_anchor(anchor, now, 15000U) == anchor);
    assert(greenhouse_sampling_advance_anchor(anchor, 12000U, 15000U) == 12000U);
}

int main(void)
{
    test_interval_and_no_drift();
    test_delayed_cycle_skips_catch_up();
    test_tick_wraparound();
    puts("PASS: sampling interval phase, monotonic drift prevention, delayed-cycle recovery and tick wraparound");
    return 0;
}
