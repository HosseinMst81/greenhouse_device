# Greenhouse telemetry component

This component validates and serializes version-2 telemetry batches, commits
immutable packets to the flash-backed journal, and runs a background MQTT
delivery task. Periodic acquisition is owned by the separate
`greenhouse_sampling` component.

## Data flow

1. Call `greenhouse_telemetry_prepare()` during startup to mount the dedicated
   `telemetry` data partition and recover the journal.
2. Start MQTT, then call `greenhouse_telemetry_start()` to create the ACK handoff
   queue and delivery task.
3. Submit a batch with `greenhouse_telemetry_submit_batch(recorded_at, readings,
   reading_count, message_id_out, record_id_out)`. Optional output arguments
   expose the generated message and journal identities only after the packet
   commits. The packet builder validates and serializes it, then the journal
   commits the exact bytes before the call returns success.
4. On each delivery cycle, the task first reads trusted UTC and durably expires
   every overdue packet. This runs while Wi-Fi or MQTT is disconnected. It then
   checks MQTT, subscribes to the device ACK topic and requires a successful
   SUBACK before publishing the oldest unexpired packet.
5. It waits for QoS 1 PUBACK and then a matching Backend application ACK. `DONE`
   and `DROP` are committed as terminal outcomes; timeout or disconnect returns
   the record to retry with bounded backoff. Every packet expires 24 hours after
   its original `recordedAt` timestamp.

The isolated demo helper `greenhouse_telemetry_send_test_batch()` submits these
simulated values:

| Metric | Value | Unit |
| --- | ---: | --- |
| `temp_ambient_1` | 24.5 | celsius |
| `humidity_ambient_1` | 90 | percent |
| `co2_level` | 1200 | ppm |

These helper values are not sensor measurements. The periodic development
provider is separate and remains disabled unless
`GREENHOUSE_TELEMETRY_ENABLE_SIMULATED_SENSORS` is explicitly enabled. It emits
bounded gradual values (21–23 °C, 88–92% humidity and 800–1200 ppm CO₂), not the
fixed values in the isolated helper. The physical AM2301/DHT21 provider uses
the public submission path with a validated two-reading temperature and
humidity batch; it does not emit a CO₂ reading.

## Packet and queue limits

- 1–32 readings per batch.
- Metric identifiers must be syntactically valid and unique in a batch.
- Values must be finite numbers.
- `recordedAt` must be a canonical UTC timestamp with millisecond precision. Its
  fixed `expiresAt` deadline is persisted as `recordedAt + 86,400,000 ms`.
- Serialized packet size is limited to 16 KiB.
- Queue metadata supports at most 300 record slots and the flash partition has a
  finite byte capacity. The queue rejects a new enqueue when its live-record
  limit or storage budget is exhausted; it does not overwrite pending records.

At the 60-second default, 300 slots hold five hours of the current 237-byte
three-reading packet, covering the four-hour offline target with a 25% margin.
At 15 seconds, the same slot limit holds 75 minutes. Sampling continues during a
network outage while the ESP32 remains powered and trusted UTC is available.
During power loss, no samples are acquired; previously committed records recover
after reboot. The full flash, RAM, compaction and wear calculations are in
[`docs/telemetry-delivery-reliability.md`](../../docs/telemetry-delivery-reliability.md).

The journal uses CRC-protected, append-only events and commit markers. The
immutable packet and fixed expiration deadline are stored together. Two journal
banks allow recovery and compaction; `DONE`, `DROP`, and `EXPIRED` records are
reclaimed during compaction. A DROP retains only its bounded reason code, never
the raw ACK JSON. ESP-IDF Wear Levelling provides block-device wear distribution
beneath the journal.

Expiration and publishing require trusted UTC time synchronized by SNTP during
the current boot. If the initial SNTP attempt fails, the time component retries
in the background after 5, 10, 20, 40, 80, 160 and then 300 seconds between
attempts until it succeeds. Telemetry resumes automatically when the retry
task establishes trusted UTC. After reboot, packets remain durable and delivery
waits until time is synchronized. Retry backoff uses monotonic time.

## MQTT and Backend contract

Publish topic: `devices/{deviceId}/telemetry`, QoS 1.

ACK topic: `devices/{deviceId}/ack`, QoS 1 subscription.

The version-2 Backend ACK contains `version`, `messageId`, `recordedAt`, and
`outcome` (`DONE` or `DROP`). Optional `reason` and `rejected` fields provide
rejection diagnostics. Firmware correlates by exact topic and `messageId`; it
validates `recordedAt` but never uses it as identity. DROP is terminal and only
its bounded reason code is retained. A broker PUBACK is not Backend persistence
confirmation.

The journal format is version 3. Existing v2 journal banks fail closed without
erasure because they do not contain a persisted expiration deadline. Before
upgrading a device with v2 queue data, drain it using the previous firmware or
preserve a full partition image for controlled offline review. The device leaves
the partition untouched; there is no automatic migration or erase path.

## Configuration

Under **Greenhouse Telemetry Configuration** in `idf.py menuconfig`:

| Setting | Default | Purpose |
| --- | ---: | --- |
| `GREENHOUSE_TELEMETRY_ACK_TIMEOUT_MS` | 60000 ms | Wait for Backend terminal ACK after PUBACK |
| `GREENHOUSE_TELEMETRY_RETRY_BASE_MS` | 5000 ms | Retry backoff base |
| `GREENHOUSE_TELEMETRY_RETRY_MAX_MS` | 60000 ms | Retry backoff ceiling |
| `GREENHOUSE_TELEMETRY_QUEUE_HIGH_WATER` | 240 records | Queue warning threshold |
| `GREENHOUSE_TELEMETRY_SAMPLE_INTERVAL_SECONDS` | 60 seconds | Periodic acquisition interval; set to 15 for connected stress testing |
| `GREENHOUSE_TELEMETRY_ENABLE_SIMULATED_SENSORS` | disabled | Select the synthetic development provider; production defaults to no provider |

Use `scripts/configure-telemetry-profile.sh 15` or `... 60` from the repository
root to preserve the current local Device configuration, enable synthetic
readings and build the chosen profile. No source changes are required between
profiles. The `GREENHOUSE_SENSOR_PROVIDER_PHYSICAL` choice is reserved; no
physical sensor driver is implemented.

See [`docs/telemetry-delivery-reliability.md`](../../docs/telemetry-delivery-reliability.md)
for journal recovery, delivery guarantees and known limits.
