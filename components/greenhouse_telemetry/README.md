# Greenhouse telemetry component

This component validates and serializes version-2 telemetry batches, commits
immutable packets to the flash-backed journal, and runs a background MQTT
delivery task. It does not acquire physical sensor readings or schedule periodic
sampling.

## Data flow

1. Call `greenhouse_telemetry_prepare()` during startup to mount the dedicated
   `telemetry` data partition and recover the journal.
2. Start MQTT, then call `greenhouse_telemetry_start()` to create the ACK handoff
   queue and delivery task.
3. Submit a batch with `greenhouse_telemetry_submit_batch(recorded_at, readings,
   reading_count)`. The packet builder validates and serializes it, then the
   journal commits the exact bytes before the call returns success.
4. The delivery task waits for MQTT, subscribes to the device ACK topic and
   requires a successful SUBACK before publishing the oldest pending packet.
5. It waits for QoS 1 PUBACK and then a matching Backend application ACK. `DONE`
   is committed as completed; `DROP` is retained in dead-letter state; timeout
   or disconnect returns the record to retry with bounded backoff.

The demo helper `greenhouse_telemetry_send_test_batch()` submits these simulated
values:

| Metric | Value | Unit |
| --- | ---: | --- |
| `temp_ambient_1` | 24.5 | celsius |
| `humidity_ambient_1` | 90 | percent |
| `co2_level` | 1200 | ppm |

These are not sensor measurements. Sensor integration should use the public
submission function after acquiring and validating real readings.

## Packet and queue limits

- 1–32 readings per batch.
- Metric identifiers must be syntactically valid and unique in a batch.
- Values must be finite numbers.
- `recordedAt` must be a canonical UTC timestamp with millisecond precision.
- Serialized packet size is limited to 16 KiB.
- Queue metadata supports at most 64 record slots and the flash partition has a
  finite byte capacity. The queue rejects a new enqueue when its live-record
  limit or storage budget is exhausted; it does not overwrite pending records.

The journal uses CRC-protected, append-only events and commit markers. The
immutable packet is separate from state-transition events. Two journal banks
allow recovery and compaction; completed records can be reclaimed, while
pending and dead-letter records are retained. ESP-IDF Wear Levelling provides
block-device wear distribution beneath the journal.

## MQTT and Backend contract

Publish topic: `devices/{deviceId}/telemetry`, QoS 1.

ACK topic: `devices/{deviceId}/ack`, QoS 1 subscription.

The version-2 Backend ACK contains `version`, `messageId`, `recordedAt`, and
`outcome` (`DONE` or `DROP`). Optional `reason` and `rejected` fields provide
rejection diagnostics. Firmware correlates by exact topic and `messageId`; it
validates `recordedAt` but never uses it as identity. The complete DROP ACK JSON
is retained in the journal's dead-letter diagnostic field. A broker PUBACK is
not Backend persistence confirmation.

The journal format is version 2. Existing version-1 journal banks are rejected
without erasure because their packets lack a trustworthy stable identity and
cannot safely be replayed to the v2-only Backend. Before upgrading a device with
existing v1 queue data, drain it against the old Backend or preserve it for
controlled offline review; do not erase the telemetry partition casually.

## Configuration

Under **Greenhouse Telemetry Configuration** in `idf.py menuconfig`:

| Setting | Default | Purpose |
| --- | ---: | --- |
| `GREENHOUSE_TELEMETRY_ACK_TIMEOUT_MS` | 60000 ms | Wait for Backend terminal ACK after PUBACK |
| `GREENHOUSE_TELEMETRY_RETRY_BASE_MS` | 5000 ms | Retry backoff base |
| `GREENHOUSE_TELEMETRY_RETRY_MAX_MS` | 60000 ms | Retry backoff ceiling |
| `GREENHOUSE_TELEMETRY_QUEUE_HIGH_WATER` | 48 records | Queue warning threshold |

See [`docs/telemetry-delivery-reliability.md`](../../docs/telemetry-delivery-reliability.md)
for journal recovery, delivery guarantees and known limits.
