#include "greenhouse_telemetry_ack_gate.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    greenhouse_telemetry_ack_gate_t gate = {0};
    const char first[] = "5150ae98-c7ad-4b64-b7d5-21c5fe7754a0";
    const char second[] = "d48e36b9-2cbf-4dd9-98d3-60aa13b76d6f";
    const char unrelated[] = "8f5841d3-f4e0-4f8c-b31f-ff53a7359a98";

    assert(!greenhouse_telemetry_ack_gate_try_reserve(&gate, first));
    greenhouse_telemetry_ack_gate_set_active(&gate, first);
    assert(!greenhouse_telemetry_ack_gate_try_reserve(&gate, unrelated));
    assert(greenhouse_telemetry_ack_gate_try_reserve(&gate, first));
    assert(!greenhouse_telemetry_ack_gate_try_reserve(&gate, first));

    /* Re-entering the same in-flight record during retry preserves its queued ACK. */
    greenhouse_telemetry_ack_gate_set_active(&gate, first);
    assert(!greenhouse_telemetry_ack_gate_try_reserve(&gate, first));

    /* A failed queue send releases the reservation so a duplicate can retry. */
    greenhouse_telemetry_ack_gate_release(&gate, first);
    assert(greenhouse_telemetry_ack_gate_try_reserve(&gate, first));

    greenhouse_telemetry_ack_gate_clear(&gate, first);
    assert(!greenhouse_telemetry_ack_gate_try_reserve(&gate, first));
    greenhouse_telemetry_ack_gate_set_active(&gate, second);
    assert(greenhouse_telemetry_ack_gate_try_reserve(&gate, second));
    assert(!greenhouse_telemetry_ack_gate_try_reserve(&gate, first));

    puts("PASS: active-message ACK filtering, duplicate suppression, retry retention and reservation release");
    return 0;
}
