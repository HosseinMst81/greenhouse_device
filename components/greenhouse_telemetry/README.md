# Greenhouse telemetry component

This component validates metric names and values, serializes one version-1 batch
packet, publishes it to `devices/{deviceId}/telemetry` with QoS 1, and waits for
the terminal Backend acknowledgement on `devices/{deviceId}/ack`.

The initial test packet contains the three explicitly simulated readings:

| Metric | Value | Unit |
| --- | ---: | --- |
| `temp_ambient_1` | 24.5 | celsius |
| `humidity_ambient_1` | 90 | percent |
| `co2_level` | 1200 | ppm |

The packet builder enforces 1–32 readings, unique syntactically valid metric
identifiers, finite values, a valid UTC timestamp, and a maximum serialized
size of 16 KiB. Backend metric-registry validation remains authoritative because
the registry is outside this firmware repository. It does not read physical
sensors or schedule periodic transmission.

The broker PUBACK confirms receipt by the MQTT broker. Only the terminal
application ACK indicates the Backend Worker reached `DONE` or `DROP`.

## ACK wire format

The device subscribes to `devices/{deviceId}/ack` at QoS 1 and validates the
Backend version-1 JSON envelope: integer `version`, canonical UTC `recordedAt`,
and `outcome` (`DONE` or `DROP`). Optional `reason` must be a string and
`rejected` must be an array. Rejected-reading entries follow the Backend shape
`{ metric: string, value: number, reason: string }`; firmware records the array
count without needing to interpret individual rejection details.

The ACK contract has no message ID. Firmware therefore allows exactly one
telemetry packet in flight and accepts an ACK only when its `recordedAt` exactly
matches that packet and it arrives on the device-specific ACK topic. Duplicate,
late, and unrelated timestamps are ignored. Timestamp matching cannot
distinguish a replayed ACK if two packets for the same device reuse the exact
same timestamp; the Backend contract does not provide a stronger correlation
guarantee.

The durable-delivery design, storage evaluation, state machine, capacity
envelope, crash boundaries, and outstanding Backend alignment decisions are
tracked in [`docs/telemetry-delivery-reliability.md`](../../docs/telemetry-delivery-reliability.md).
The queue-to-wire boundary is declared in
`include/greenhouse_telemetry_protocol_adapter.h`; it intentionally has no
default adapter until Backend and firmware agree on packet identity and ACK
correlation.

Configure the ACK timeout under **Greenhouse Telemetry Configuration** in
`idf.py menuconfig`.
