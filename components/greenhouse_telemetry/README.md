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

The commissioning brief names the terminal outcomes `DONE` and `DROP` but does
not include the actual ACK payload schema. The current parser therefore accepts
only the exact four-byte payloads `DONE` and `DROP`, with no JSON fields or
additional framing. Confirm this wire representation against the Backend
protocol before the physical end-to-end test.

Configure the ACK timeout under **Greenhouse Telemetry Configuration** in
`idf.py menuconfig`.
