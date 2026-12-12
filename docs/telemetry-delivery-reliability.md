# Durable telemetry delivery and storage

This document describes the implementation in the current device branch. The
queue and journal are implemented and host-tested. Target-board flash behavior,
Backend idempotency under replay, and physical power-loss recovery still require
acceptance testing.

## Architecture

The telemetry component separates three responsibilities:

- `greenhouse_telemetry_protocol.c` validates readings, serializes version-2
  packets and parses Backend ACK messages.
- `greenhouse_telemetry_journal.c` implements an append-only journal over a
  small read/write/erase interface. It has no ESP-IDF dependency and is tested
  with a simulated flash device on the host.
- `greenhouse_telemetry_queue.c` connects the journal to the dedicated ESP-IDF
  partition through Wear Levelling and serializes access with a mutex.

`greenhouse_telemetry.c` owns the background delivery task and the bounded
FreeRTOS ACK handoff queue. Each cycle checks trusted UTC and commits all due
`EXPIRED` events before checking MQTT connectivity or ACK subscription
readiness. MQTT callbacks copy incoming topic and payload bytes into owned
storage; parsing and flash updates happen in the delivery task.

If the initial SNTP attempt fails, `greenhouse_time` starts a background retry
task. It retries after 5, 10, 20, 40, 80, 160 and then 300 seconds between
failures, remaining at the five-minute ceiling until synchronization succeeds.
The successful retry sets the current-boot UTC trust flag used by telemetry,
so expiration and delivery resume without reboot. The flag is reset on reboot;
an unsynchronized clock is never used to expire or publish queued records.

### Component architecture

```mermaid
flowchart TD
    APP[app_main] --> WIFI[Wi-Fi station]
    APP --> TIME[SNTP / UTC time and bounded runtime retry]
    APP --> MQTT[MQTT transport and TLS]
    APP --> TEL[Telemetry service]
    SENSOR[Future physical sensor task] --> API[submit_batch API]
    API --> PROTO[Protocol v2 serializer]
    TEL --> PROTO
    TEL --> QUEUE[Telemetry queue]
    QUEUE --> JOURNAL[Two-bank journal]
    JOURNAL --> WL[ESP-IDF Wear Levelling]
    WL --> FLASH[Telemetry Flash partition]
    MQTT --> CALLBACK[MQTT event callback]
    CALLBACK --> HANDOFF[Bounded ACK handoff queue]
    HANDOFF --> TEL
    TEL --> EXPIRE[Trusted UTC expiry check]
    EXPIRE --> MQTT
```

### Persistent queue architecture

```mermaid
flowchart TD
    SAMPLE[Actual sensor batch] --> UUID[Generate UUIDv4]
    UUID --> SERIALIZE[Build immutable v2 packet]
    SERIALIZE --> RECORD[Append record metadata and packet]
    RECORD --> CRC[Write CRC and commit marker]
    CRC --> PENDING[Persisted pending record]
    PENDING --> STATES[Append delivery state events]
    STATES --> DONE[Matching DONE: completed]
    STATES --> DROP[Matching DROP: terminal retirement]
    STATES --> EXPIRED[24h TTL: local EXPIRED]
    DONE --> RECLAIM[Reclaim during bank compaction]
    DROP --> RECLAIM
    EXPIRED --> RECLAIM
    PENDING --> BANK[Alternate-bank compaction]
    DROP --> BANK
```

### Device delivery state machine

```mermaid
stateDiagram-v2
    [*] --> PERSISTED
    PERSISTED --> PUBLISHING: ACK subscription ready
    PUBLISHING --> WAITING_FOR_PUBACK: MQTT publish accepted
    PUBLISHING --> RETRY_PENDING: publish failure
    WAITING_FOR_PUBACK --> WAITING_FOR_BACKEND_ACK: broker PUBACK
    WAITING_FOR_PUBACK --> RETRY_PENDING: timeout / disconnect
    WAITING_FOR_BACKEND_ACK --> COMPLETED: matching v2 DONE committed
    WAITING_FOR_BACKEND_ACK --> DROPPED: matching v2 DROP committed
    WAITING_FOR_BACKEND_ACK --> RETRY_PENDING: timeout / disconnect
    RETRY_PENDING --> PUBLISHING: backoff elapsed
    COMPLETED --> [*]
    DROPPED --> [*]
    EXPIRED --> [*]
```

### Telemetry delivery sequence

```mermaid
sequenceDiagram
    participant Sensor as Sensor task
    participant Queue as Flash journal
    participant Device as Delivery task
    participant Broker as MQTT broker
    participant Backend as Backend worker
    Sensor->>Device: Submit readings and UTC sample timestamp
    Device->>Device: Generate UUIDv4 and serialize immutable v2 packet
    Device->>Device: Persist expiresAt = recordedAt + 24 hours
    Device->>Queue: Commit packet, messageId, expiresAt and CRC
    Queue-->>Device: Durable record ID
    Device->>Device: Read trusted UTC and commit due EXPIRED events
    Note over Device: Runs even while Wi-Fi or MQTT is disconnected
    Device->>Device: Check MQTT connection and ACK SUBACK readiness
    Device->>Broker: Subscribe device ACK topic at QoS 1
    Broker-->>Device: Successful SUBACK granting QoS 1
    Device->>Broker: Publish persisted bytes at QoS 1
    Broker-->>Device: PUBACK (transport only)
    Broker->>Backend: Deliver telemetry packet
    Backend->>Backend: Validate, persist measurements and packet receipt
    Backend-->>Broker: Terminal ACK with same messageId
    Broker-->>Device: Deliver device-specific terminal ACK
    Device->>Queue: Commit DONE or DROP terminal event
    Note over Device,Queue: The expiry check runs before MQTT readiness on every delivery cycle
```

### Boot recovery lifecycle

```mermaid
flowchart TD
    BOOT[Boot] --> MOUNT[Mount telemetry partition]
    MOUNT --> BANKS[Inspect both journal banks]
    BANKS --> SELECT[Select newest committed valid generation]
    SELECT --> SCAN[Scan event boundaries and commit markers]
    SCAN --> CRC[Validate header, payload and packet CRCs]
    CRC --> REBUILD[Rebuild record metadata and expiry deadlines]
    REBUILD --> PENDING[Restore persisted / retry records]
    REBUILD --> TERMINAL[Restore DONE / DROP / EXPIRED terminal states]
    REBUILD --> INFLIGHT[Convert interrupted in-flight records to RETRY_PENDING]
    SCAN --> TORN[Ignore incomplete uncommitted tail]
    PENDING --> DELIVER[Resume single-record delivery]
    DEAD --> DELIVER
    INFLIGHT --> DELIVER
```

## Persistent storage layout

`partitions.csv` targets a 4 MiB ESP32 flash device:

| Partition | Offset | Size | Use |
| --- | ---: | ---: | --- |
| NVS | `0x9000` | `0x6000` | ESP-IDF settings |
| PHY init | `0xF000` | `0x1000` | Radio calibration |
| Factory app | `0x10000` | `0x180000` | Firmware |
| Telemetry | `0x190000` | `0x270000` | Wear-levelled queue journal |

The journal format is version 3 and divides the telemetry partition into two aligned banks. Each bank
has a generation header and commit marker. Events contain a format version,
lengths, event ID, CRC values and a commit marker written after the event data.
A record event stores the UUIDv4 `messageId`, sample timestamp, fixed `expiresAt`
epoch-millisecond deadline, metadata and the exact immutable serialized packet.
The deadline is calculated once at queue admission as the sample timestamp plus
86,400,000 milliseconds. State changes are separate append-only events referencing
the local record ID. A DROP stores only its bounded reason string; raw ACK JSON is
never written to Flash.

On boot, the journal selects the newest valid committed bank, scans committed
events, verifies integrity, and rebuilds in-memory record state. In-flight
`PUBLISHING`, `WAITING_FOR_PUBACK`, and `WAITING_FOR_BACKEND_ACK` records become
`RETRY_PENDING`. `COMPLETED`, `DROPPED`, and `EXPIRED` records remain terminal. A torn
uncommitted tail is not exposed as a valid record. Compaction writes a new bank,
copies live records, commits the new generation, then makes it active. Completed
`COMPLETED`, `DROPPED`, and `EXPIRED` records are reclaimed; only active records
are retained.

The telemetry partition is `0x270000` bytes (2,555,904); each journal bank is
`0x138000` bytes (1,277,952), including its header and commit marker. Queue
admission reserves one small terminal state event for every pending record. This
ensures that `DONE`, `DROP`, or `EXPIRED` can be durably committed after admission.

The queue is bounded by both storage bytes and
`GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS` (64 slots). The maximum serialized
telemetry packet is 16 KiB. A three-reading example packet is 237 bytes. Each
pending packet reserves its record event and one small terminal state event; DROP
reason strings are bounded by the existing reason field. Terminal records are
removed from the live index during compaction. The configured high-water
warning defaults to 48 records. If byte or slot capacity is exhausted, enqueue
returns `ESP_ERR_NO_MEM`; existing pending records remain intact and are never
overwritten.

For a successful three-reading delivery, the journal currently writes about
1,200 logical bytes per packet before compaction: one 496-byte record event and
four 176-byte state events (`PUBLISHING`, publish accepted, PUBACK, terminal
`DONE` or `DROP`). Retries
add state events; DROP does not retain its raw ACK envelope. The physical
erase/write amplification depends on Wear Levelling and the
actual retry/compaction pattern. No periodic sample interval is configured, so
a daily write rate or Flash lifetime cannot be stated honestly. For an interval
of `T` seconds, the baseline logical journal traffic is approximately
`1,200 × 86,400 / T` bytes per day, before retries and compaction. Measure erase
distribution and queue growth on the actual module before setting a product
sampling interval.

## Delivery lifecycle

| State | Meaning | Recovery / next action |
| --- | --- | --- |
| `PERSISTED` | Immutable packet and local record ID committed | Eligible for delivery |
| `PUBLISHING` | Delivery attempt has started | Recovered as retry pending after reset |
| `WAITING_FOR_PUBACK` | MQTT publish accepted; waiting for broker confirmation | Recovered as retry pending after reset |
| `WAITING_FOR_BACKEND_ACK` | Broker PUBACK received; application result pending | Recovered as retry pending after reset |
| `RETRY_PENDING` | Publish failed, connection dropped, or ACK timed out | Retry the same persisted bytes after backoff |
| `COMPLETED` | Matching Backend `DONE` committed | Reclaimed during compaction |
| `DROPPED` | Matching Backend `DROP` committed; bounded reason retained | Reclaimed during compaction |
| `EXPIRED` | Sample is at least 24 hours old | Reclaimed during compaction |

The retry base and ceiling default to 5 and 60 seconds. The delivery task uses
bounded exponential backoff with jitter. The MQTT transport has its own bounded
reconnect policy (5 attempts by default, 1–16 seconds plus jitter). The
application processes one telemetry packet at a time until a terminal ACK, expiry,
or retry condition is committed. Retry/backoff uses monotonic FreeRTOS ticks. TTL
decisions use UTC epoch milliseconds only after SNTP has succeeded during the
current boot. The delivery task checks and commits expiration before it checks
MQTT connectivity or ACK subscription readiness, so offline records still
expire and become reclaimable while the broker is unavailable. Journal compaction
reclaims terminal records as space is needed. After reboot, delivery and
expiration remain paused until trusted UTC time is synchronized; the persisted
sample-based deadline is never reset. A failed initial SNTP attempt is retried
in the background with bounded exponential delays from 5 seconds to 5 minutes;
successful synchronization automatically releases the telemetry time gate.

## MQTT and Backend contract

- Telemetry publish: `devices/{deviceId}/telemetry`, QoS 1.
- Application ACK subscription: `devices/{deviceId}/ack`, QoS 1.
- MQTT protocol: 3.1.1, persistent session configured (`cleanSession=false`).
- TLS certificate verification is enabled by default.
- A successful SUBACK is required before a telemetry publish.
- The broker must grant the requested subscription QoS 1; a lower granted QoS
  leaves the telemetry worker gated.
- Broker PUBACK is transport receipt only. It does not mean the Backend Worker
  stored or processed the packet.
- A terminal Backend ACK must be version 2 and carry the exact persisted
  `messageId`. `DONE` completes the record. `DROP` terminally retires the record
  while retaining only its bounded reason code.

Firmware correlates by device-specific topic and exact `messageId`. `recordedAt`
is validated as canonical UTC sample time but is never used as packet identity.
Only one packet is in flight to keep delivery and recovery deterministic.

The v3 journal intentionally fails closed on existing v2 banks. V2 metadata has
no persisted expiration deadline and may contain full DROP diagnostics, so the
firmware does not reinterpret or rewrite it automatically. Before upgrading a
device with v2 data, drain its pending records using the previous firmware or
preserve a full partition image for controlled offline review. On detection, the
device reports an unsupported/corrupt journal diagnostic and leaves the partition
untouched. There is no automatic migration or erase path.

The intended delivery property is durable at-least-once delivery. A power loss
after Backend persistence but before the local `DONE` commit can cause replay.
Backend-side idempotency is needed to prevent duplicate application records;
this repository alone cannot prove exactly-once behavior.

## Public submission path

After `greenhouse_telemetry_start()` succeeds, application code can call
`greenhouse_telemetry_submit_batch(recorded_at, readings, reading_count)`. It
generates a new UUIDv4, validates 1–32 unique metric identifiers and finite
values, builds the strict version-2 packet, and returns success only after the
queue commit succeeds.
The caller should treat queue-full and storage errors as failed submissions and
must not report the sample as durably accepted.

The `greenhouse_telemetry_send_test_batch()` helper creates three simulated
readings for an explicitly isolated test. Normal startup does not call it, so
the device does not publish fabricated measurements. There is no physical
sensor acquisition driver, periodic sampling scheduler, calibration path, or
GPIO/I²C/SPI assignment in this repository yet.

## Host verification

Run:

```bash
tests/host/run.sh
```

The native tests cover protocol construction and ACK parsing, lifecycle
transitions, journal persistence across simulated reboot, interrupted writes,
CRC corruption detection, retry recovery, capacity and compaction. They use a
fake flash implementation. They do not execute the ESP-IDF Wear Levelling
component or prove behavior on an ESP32.

## Required hardware and Backend acceptance

Before making production reliability claims, test the actual target board and
Backend together:

1. Confirm the fitted flash size and that the flashed partition table matches
   `partitions.csv`.
2. Enqueue records, remove power at each journal write/commit boundary, reboot,
   and verify that every previously committed pending packet is recoverable.
3. Exercise Wi-Fi loss, broker loss, TLS certificate errors, MQTT reconnect,
   ACK timeout, delayed/duplicate/mismatched ACK, and Backend `DROP`.
4. Verify that `DONE`, `DROP`, and `EXPIRED` records are reclaimed and active
   pending records survive compaction without corruption.
5. Confirm Backend idempotency for a replay after the Backend stored a packet but
   before the device committed the terminal ACK.
6. Record board model/revision, power supply, flash details, firmware commit,
   ESP-IDF version and observed results in the hardware acceptance record.

A successful host test or compile is not a substitute for this test campaign.
