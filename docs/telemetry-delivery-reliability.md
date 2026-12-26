# Durable telemetry delivery and storage

This document describes the implementation in the current device branch. The
queue and journal are implemented and host-tested. The ESP32-D0WD-V3 board has
also booted the current firmware, recovered its 159 pending records, and
completed MQTT connection, QoS 1 ACK subscription and broker PUBACK. Backend
terminal ACK and physical power-loss recovery still require acceptance testing.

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
events, verifies integrity, and rebuilds in-memory record state. Event headers
and commit markers must validate before their lengths are trusted. If an event
has a valid header and commit marker but its payload CRC is wrong, recovery
records the damaged event, skips it, and continues scanning later events. State
events that refer to a record whose record event was lost are skipped as
orphans. If a state event itself is damaged, later state events are skipped as
well so an incomplete state history cannot trigger an invalid transition; any
in-flight record is replayed from its last trusted state. Recovery then compacts
all intact live records into the alternate
bank and commits that bank before it becomes active. The previous bank remains
available until a later compaction reuses it. The affected telemetry packet
cannot be reconstructed and is reported as lost; intact packets remain
deliverable. A damaged header or commit marker still stops scanning because the
next event boundary cannot be trusted.

Every new event's header and payload are read back and compared before its
commit marker is written. This prevents a write that reports success while
storing different bytes from becoming a committed event. The commit marker is
also read back after writing. This detects immediate storage faults; it cannot
prevent later physical flash failure or damage from power loss outside the
Wear Levelling guarantees.

In-flight
`PUBLISHING`, `WAITING_FOR_PUBACK`, and `WAITING_FOR_BACKEND_ACK` records become
`RETRY_PENDING`. `COMPLETED`, `DROPPED`, and `EXPIRED` records remain terminal. A torn
uncommitted tail is not exposed as a valid record. Compaction writes a new bank,
copies live records, commits the new generation, then makes it active. Completed
`COMPLETED`, `DROPPED`, and `EXPIRED` records are reclaimed; only active records
are retained.

The telemetry partition is `0x270000` bytes (2,555,904). In the configured
512-byte safe Wear Levelling mode, ESP-IDF reserves space for its configuration,
two state copies, one dummy page and two safe-mode transaction pages. The logical
Wear Levelling size exposed to the journal is `0x266000` bytes; each journal bank
is therefore `0x133000` bytes (1,257,472), including its header and commit marker. Queue
admission reserves one small terminal state event for every pending record. This
ensures that `DONE`, `DROP`, or `EXPIRED` can be durably committed after admission.

The queue is bounded by both storage bytes and
`GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS` (300 slots). The maximum serialized
telemetry packet is 16 KiB. A three-reading example packet is 237 bytes. Each
pending packet reserves its record event and one small terminal state event; DROP
reason strings are bounded by the existing reason field. Terminal records are
removed from the live index during compaction. The configured high-water
warning defaults to 240 records (80% of the slot limit). If byte or slot capacity
is exhausted, enqueue returns `ESP_ERR_NO_MEM`; existing pending records remain
intact and are never overwritten.

### Periodic acquisition and offline capacity

The `greenhouse_sampling` component owns a dedicated FreeRTOS acquisition task.
Its interval is `CONFIG_GREENHOUSE_TELEMETRY_SAMPLE_INTERVAL_SECONDS` (60 seconds
by default; 15 seconds is the minimum supported development setting). It uses
`vTaskDelayUntil()` against a monotonic tick anchor. It waits one full configured
interval before the first acquisition. If acquisition or another delay consumes
a full interval, the task re-anchors at the current tick and waits one full
interval; it never emits catch-up samples. The task does not inspect MQTT
connectivity and ends each cycle after the durable submission API returns.

The provider interface returns one batch with explicit per-reading states:
valid, unavailable, invalid, or stale. Every batch must contain exactly one
finite, valid temperature (`temp_ambient_1`) and humidity
(`humidity_ambient_1`) reading; one CO₂ reading (`co2_level`) is optional. The
AM2301/DHT21 provider therefore submits a valid two-reading batch and does not
fabricate CO₂. Unknown, duplicate, stale, invalid, non-finite or unavailable
readings reject the whole cycle. The sample's trusted UTC timestamp is captured
after provider acquisition, and trusted time is checked again before
serialization. If trusted UTC is unavailable, the cycle is skipped.

The Kconfig provider choice defaults to `GREENHOUSE_SENSOR_PROVIDER_NONE`.
`CONFIG_GREENHOUSE_TELEMETRY_ENABLE_SIMULATED_SENSORS` explicitly selects the
development-only synthetic provider. It produces complete three-reading batches
with bounded gradual variation (temperature 21–23 °C, humidity 88–92%, CO₂
800–1200 ppm) and logs `SYNTHETIC_DEVELOPMENT`; these values are never physical
sensor evidence. The physical AM2301/DHT21 provider captures and validates the
sensor's 40-bit pulse frame with the ESP32 RMT peripheral, then submits only
temperature and humidity. Its configurable DATA GPIO defaults to GPIO4; the
actual board's D4-to-GPIO4 mapping and electrical installation must still be
verified on hardware. `scripts/configure-telemetry-profile.sh 15` and `... 60`
create local ignored profile configs, preserve the current provisioned Device
configuration, explicitly enable synthetic readings and build the selected
interval without source edits.

The 4 MiB partition table gives the journal a 2,555,904-byte physical partition,
with two 1,257,472-byte logical banks after Wear Levelling overhead. The journal's in-memory record structure is 200 bytes, so
the 300-entry live index occupies 60,000 bytes. For the existing 237-byte
three-reading packet:

- Four hours at 60 seconds requires 240 records.
- A 25% capacity margin requires 300 records; the configured slot limit is 300.
- A record event occupies 496 bytes (32-byte event header, 448-byte aligned
  metadata-plus-packet payload, and 16-byte commit marker).
- A state event occupies 176 bytes (32-byte header, 128-byte aligned state,
  and 16-byte commit marker).
- The compaction admission calculation reserves one record snapshot and one
  terminal state event per live record: 672 bytes per sample, or 201,600 bytes
  for 300 samples. This is 16.0% of one bank.
- The 300 slots represent five hours at 60 seconds, providing one hour beyond
  the four-hour target. The high-water warning begins at 240 samples.
- At 15 seconds, 300 slots represent 75 minutes. Four hours at that interval
  would require 960 records and is not supported by the configured slot limit.

The byte budget remains authoritative for larger packets: at the 16 KiB packet
maximum, terminal-capacity reservation limits admission to 75 live records even
though 300 index slots exist. The exact accepted count depends on
packet length. Queue-full admission fails without overwriting pending records.

The linked ESP32 image reports a 60,104-byte `s_journal` object, including its
60,000-byte record index. Startup's temporary record-list allocation is another
60,000 bytes and is released after recovery diagnostics. Compaction allocates a
16,385-byte packet buffer, a 1,200-byte diagnostic-offset array, and a per-record
snapshot buffer (434 bytes for the three-reading packet). The sampler task is
created with a 4 KiB stack. The complete firmware currently uses 107,759 bytes
of static DRAM out of 180,736, leaving 72,977 bytes for runtime heap and stacks
before dynamic allocations. Startup and compaction have temporary allocations
as listed above; minimum free heap and stack high-water marks still require
measurement on the target board.

For a successful three-reading delivery, the journal currently writes about
1,200 logical bytes per packet before compaction: one 496-byte record event and
four 176-byte state events (`PUBLISHING`, publish accepted, PUBACK, terminal
`DONE` or `DROP`). Retries
add state events; DROP does not retain its raw ACK envelope. The physical
erase/write amplification depends on Wear Levelling and the
actual retry/compaction pattern. Logical writes are approximately 1.728 MB/day
at 60-second sampling and 6.912 MB/day at 15-second sampling, before retries and
compaction. A retry adds two to four 176-byte state events (352–704 logical
bytes), depending on whether the failure occurs before PUBACK or while waiting
for the Backend terminal ACK. During a complete network outage, only the 496-byte
record event is written per accepted sample; the terminal event is reserved in capacity
calculations, not written in advance. Each retry adds state events; compaction
rewrites one snapshot per live record. Wear Levelling distributes physical
erases, but actual erase amplification and flash lifetime require device
measurements and cannot be inferred from logical bytes alone.

While the ESP32 remains powered, acquisition continues on its monotonic schedule
during Wi-Fi, Broker, or Backend outages. Each valid complete batch is accepted
only after its immutable packet is committed to Flash. Existing pending records
are not overwritten. When delivery recovers, the existing single-inflight worker
resumes the oldest record using the same persisted bytes and message ID.

During an actual power outage, the board cannot acquire measurements. Previously
committed records survive reboot; incomplete journal tails are ignored and
in-flight delivery states recover as retry-pending. Sampling can resume only
after startup and trusted UTC synchronization. No backup-power capability is
assumed.

The delivery worker remains single-inflight. During backlog drain, each newly
accepted sample adds one pending record and each committed `DONE`, `DROP`, or
`EXPIRED` removes one from the pending count. At the 60-second profile, the
successful terminal throughput must average faster than one record per minute
for the backlog to shrink; at 15 seconds it must average faster than one record
per 15 seconds. If Backend ACKs remain unavailable, the backlog cannot drain.
The 60-second terminal ACK timeout and bounded retry delays mean an individual
record can occupy the in-flight slot for a long time. Median/worst-case publish
latency, 240-record drain time, queue growth during concurrent sampling, and
recovery under delayed/lost/duplicate/mismatched ACKs require a live broker and
Backend test; no such test environment was available for this implementation.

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
The MQTT event callback validates the ACK envelope and topic, then accepts only
an ACK matching that active in-flight message ID. It reserves one queue slot for
that message ID, so repeated copies of the same terminal ACK are discarded before
they can fill the bounded handoff queue. The reservation remains active across
publish retries and is cleared only after the terminal journal transition is
committed. If the queue send itself fails, the reservation is released so a later
duplicate can be tried again. A reboot clears the in-memory reservation; the
durable record is then replayed and the Backend can return its idempotent ACK.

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
`greenhouse_telemetry_submit_batch(recorded_at, readings, reading_count,
message_id_out, record_id_out)`. Optional output arguments expose the generated
identity only after the Flash journal commit succeeds. The function
generates a new UUIDv4, validates 1–32 unique metric identifiers and finite
values, builds the strict version-2 packet, and returns success only after the
queue commit succeeds.
The caller should treat queue-full and storage errors as failed submissions and
must not report the sample as durably accepted.

The `greenhouse_telemetry_send_test_batch()` helper remains an isolated manual
demo and is not used by the automatic sampler. Periodic synthetic sampling is
available only when `CONFIG_GREENHOUSE_TELEMETRY_ENABLE_SIMULATED_SENSORS` is
explicitly enabled in a development profile. Normal production configuration
keeps the no-provider choice. The optional physical provider currently supports
AM2301/DHT21 temperature and humidity on a configurable GPIO. The driver does
not provide calibration or CO₂ acquisition; electrical installation and the
board-specific GPIO mapping require target-board acceptance.
The separate optional GPIO output bench component is disabled by default and
does not participate in sampling or telemetry.

The sampler starts automatically during normal firmware startup after the
telemetry delivery service is initialized. It waits one complete configured
interval before its first acquisition and uses monotonic no-catch-up scheduling.
`CONFIG_GREENHOUSE_TELEMETRY_SAMPLE_INTERVAL_SECONDS` defaults to 60 seconds;
`scripts/configure-telemetry-profile.sh 15` and `... 60` create local synthetic
development profiles without source edits. Both profiles preserve the existing
Device credentials and keep commissioning validation disabled.

The one-time commissioning validation publish is intended only for a
validation-only credential during initial provisioning. An already active
operational Device credential is authorized for `/telemetry` publish and `/ack`
subscribe, but not `/validation` publish. Therefore
`CONFIG_GREENHOUSE_MQTT_RUN_COMMISSIONING_VALIDATION` defaults to disabled and
must be enabled only for the validation-only commissioning flow. Running that
exchange with an active credential causes the Backend authorizer to deny it;
EMQX deployments configured to disconnect on authorization denial close the
Device session.

## Host verification

Run:

```bash
tests/host/run.sh
```

The native tests cover protocol construction and ACK parsing, lifecycle
transitions, journal persistence across simulated reboot, interrupted writes,
silent write corruption detection, committed-event CRC isolation, recovery of
later intact records, reboot after compaction, capacity and compaction. The
journal tests reject any individual read/write that crosses the configured
512-byte logical-sector boundary. They do not execute the ESP-IDF Wear Levelling
component or prove behavior on an ESP32.

### Wear Levelling page-boundary I/O

ESP-IDF v6.1.1's `WL_Flash::read()` and `WL_Flash::write()` calculate the number
of mapped pages from `(length - 1) / page_size` without including the starting
address's offset within that page. A single request that begins near the end of
a 4096-byte page and crosses into the next page can therefore continue into the
physical dummy page without remapping it. When that page later rotates through
the Wear Levelling erase cycle, those bytes can be erased even though the journal
event's header and commit marker remain valid.

The journal now splits every read and write at its configured logical-sector
boundary. The supported logical sector sizes (512 or 4096 bytes) divide the
physical 4096-byte erase page, so no individual journal I/O call crosses a
Wear Levelling page boundary. This applies to event headers, aligned payloads,
tail padding, commit markers, recovery scans, diagnostic reads and compaction.

### Field incident: event 647

A read-only raw backup of the ESP32 telemetry partition was analyzed after
recovery reported `bank=0 offset=0x25ee0 event_id=647 type=1 length=398`. The
on-device partition table matches `partitions.csv`; the Wear Levelling state
copies and configuration are readable, and no safe-mode erase-recovery marker
was pending. The active journal bank header and commit marker are valid. Of 782
committed events scanned offline, event 647 is the only event with a payload CRC
mismatch; its event-header CRC and commit marker are valid.

Event 647's 398-byte payload contains 197 bytes of record metadata followed by
a 201-byte immutable packet. The packet's first 59 bytes are intact, the next
128 bytes are erased (`0xFF`), and the final 14 bytes are intact. The aligned
metadata-plus-packet write began at logical offset `0x25f00` and crossed the
`0x26000` physical page boundary; the separate tail write after that boundary
survived. This byte pattern is consistent with the page-crossing defect above.
The stored event payload CRC is `0x3298190e` and the calculated CRC is
`0xd6743bb7`; the packet's own stored CRC is `0x4e0885ac` and its calculated
CRC is `0xaae4a715`.

The offline replay also found 278 record events and 504 state events with no
invalid lifecycle transitions. There are 118 completed records and 160 pending
records; 159 pending packets pass both outer-event and inner-packet CRC checks.
The single damaged record is ID `143`, and no later state event references it.
Thus a reviewed salvage can retain all 159 valid pending packets and reclaim
the 118 already-completed records, while necessarily omitting the one
unrecoverable pending packet. No such rewrite has been applied to the device.

The affected packet bytes cannot be reconstructed from either checksum. The
other 781 committed events passed the offline event CRC/commit checks. Following
explicit approval, a one-time recovery build matched the damaged event against
its complete incident fingerprint (bank, offset, event ID, record ID, metadata,
stored/calculated CRCs, and erased packet span). It omitted only record 143 and
committed a compacted generation 2 in bank 1. The device confirmed
`pending=159`, `dropped=0`, `expired=0`, and `completed=0`; the 118 previously
completed records were reclaimed during compaction. The older generation in
bank 0 was not erased by this migration.

The temporary allowlist and recovery Kconfig switch were removed from the
production source immediately after the migration committed. The current
firmware also contains a general recovery path for future committed payload
corruption: it skips the damaged event, continues scanning, and commits intact
live records into the alternate bank. It still fails closed when an event header
or commit marker is invalid because the next event boundary cannot be trusted.
The device was rebooted with the current build and independently recovered the
same 159 pending records. The full raw partition backup is retained at
`~/Documents/greenhouse-telemetry-before-recovery-20261226.bin` (2,555,904 bytes,
SHA-256 `22d5f261c5daf632d4253447a3068f867c928823f357e90038b52552c24c9d13`);
keep this backup until post-migration acceptance is complete. Do not erase or
reformat the telemetry partition as a routine fix.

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
