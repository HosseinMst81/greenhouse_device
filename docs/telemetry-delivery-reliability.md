# Durable telemetry delivery and storage

This document describes the implementation in the current device branch. The
queue and journal are implemented and host-tested. Target-board flash behavior,
Backend idempotency under replay, and physical power-loss recovery still require
acceptance testing.

## Architecture

The telemetry component separates three responsibilities:

- `greenhouse_telemetry_protocol.c` validates readings, serializes version-1
  packets and parses Backend ACK messages.
- `greenhouse_telemetry_journal.c` implements an append-only journal over a
  small read/write/erase interface. It has no ESP-IDF dependency and is tested
  with a simulated flash device on the host.
- `greenhouse_telemetry_queue.c` connects the journal to the dedicated ESP-IDF
  partition through Wear Levelling and serializes access with a mutex.

`greenhouse_telemetry.c` owns the background delivery task and the bounded
FreeRTOS ACK handoff queue. MQTT callbacks copy incoming topic and payload bytes
into owned storage; parsing and flash updates happen in the delivery task.

## Persistent storage layout

`partitions.csv` targets a 4 MiB ESP32 flash device:

| Partition | Offset | Size | Use |
| --- | ---: | ---: | --- |
| NVS | `0x9000` | `0x6000` | ESP-IDF settings |
| PHY init | `0xF000` | `0x1000` | Radio calibration |
| Factory app | `0x10000` | `0x180000` | Firmware |
| Telemetry | `0x190000` | `0x270000` | Wear-levelled queue journal |

The journal divides the telemetry partition into two aligned banks. Each bank
has a generation header and commit marker. Events contain a format version,
lengths, event ID, CRC values and a commit marker written after the event data.
A record event stores metadata plus the exact immutable serialized packet. State
changes are separate append-only events referencing the local record ID.

On boot, the journal selects the newest valid committed bank, scans committed
events, verifies integrity, and rebuilds in-memory record state. In-flight
`PUBLISHING`, `WAITING_FOR_PUBACK`, and `WAITING_FOR_BACKEND_ACK` records become
`RETRY_PENDING`; a recovered `REJECTED` record is moved to `DEAD_LETTER`. A torn
uncommitted tail is not exposed as a valid record. Compaction writes a new bank,
copies live records, commits the new generation, then makes it active. Completed
records are reclaimed; pending and dead-letter records are retained.

The journal is bounded by both storage bytes and `GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS`
(64 slots). The maximum serialized packet is 16 KiB. Actual backlog depends on
packet sizes, metadata, retry events and dead-letter records. The configured
high-water warning defaults to 48 records. If capacity is exhausted, enqueue
fails and existing pending records remain intact; the firmware does not silently
overwrite the oldest record.

## Delivery lifecycle

| State | Meaning | Recovery / next action |
| --- | --- | --- |
| `PERSISTED` | Immutable packet and local record ID committed | Eligible for delivery |
| `PUBLISHING` | Delivery attempt has started | Recovered as retry pending after reset |
| `WAITING_FOR_PUBACK` | MQTT publish accepted; waiting for broker confirmation | Recovered as retry pending after reset |
| `WAITING_FOR_BACKEND_ACK` | Broker PUBACK received; application result pending | Recovered as retry pending after reset |
| `RETRY_PENDING` | Publish failed, connection dropped, or ACK timed out | Retry the same persisted bytes after backoff |
| `COMPLETED` | Matching Backend `DONE` committed | Reclaimed during compaction |
| `REJECTED` | Backend `DROP` committed | Converted to dead-letter on recovery |
| `DEAD_LETTER` | Rejected packet and reason retained | Not automatically retried |

The retry base and ceiling default to 5 and 60 seconds. The delivery task uses
bounded exponential backoff with jitter. The MQTT transport has its own bounded
reconnect policy (5 attempts by default, 1–16 seconds plus jitter). The
application processes one telemetry packet at a time until a terminal ACK or
retry condition is committed.

## MQTT and Backend contract

- Telemetry publish: `devices/{deviceId}/telemetry`, QoS 1.
- Application ACK subscription: `devices/{deviceId}/ack`, QoS 1.
- MQTT protocol: 3.1.1, persistent session configured (`cleanSession=false`).
- TLS certificate verification is enabled by default.
- A successful SUBACK is required before a telemetry publish.
- Broker PUBACK is transport receipt only. It does not mean the Backend Worker
  stored or processed the packet.
- A terminal Backend ACK with `outcome: DONE` completes the record. `DROP`
  records the rejection reason in dead-letter state.

The version-1 ACK has no packet/message ID. The current firmware therefore
correlates by the device-specific topic and exact `recordedAt` value and permits
only one in-flight packet. This has an ambiguity if two packets for the same
Device reuse the exact timestamp. The Backend must echo the timestamp exactly.
Do not introduce parallel in-flight packets or a new wire identity field without
coordinating a versioned protocol and idempotency behavior with the Backend.

The intended delivery property is durable at-least-once delivery. A power loss
after Backend persistence but before the local `DONE` commit can cause replay.
Backend-side idempotency is needed to prevent duplicate application records;
this repository alone cannot prove exactly-once behavior.

## Public submission path

After `greenhouse_telemetry_start()` succeeds, application code can call
`greenhouse_telemetry_submit_batch(recorded_at, readings, reading_count)`. It
validates 1–32 unique metric identifiers and finite values, builds the strict
version-1 packet, and returns success only after the queue commit succeeds.
The caller should treat queue-full and storage errors as failed submissions and
must not report the sample as durably accepted.

The current `greenhouse_telemetry_send_test_batch()` helper creates three
simulated readings. There is no physical sensor acquisition driver, periodic
sampling scheduler, calibration path, or GPIO/I²C/SPI assignment in this
repository yet.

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
4. Verify that completed records are reclaimed and pending/dead-letter records
   survive compaction without corruption.
5. Confirm Backend idempotency for a replay after the Backend stored a packet but
   before the device committed the terminal ACK.
6. Record board model/revision, power supply, flash details, firmware commit,
   ESP-IDF version and observed results in the hardware acceptance record.

A successful host test or compile is not a substitute for this test campaign.
