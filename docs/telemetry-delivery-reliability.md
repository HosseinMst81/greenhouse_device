# Durable telemetry delivery design and Backend alignment

## Current implementation baseline

The firmware currently builds a version-1 packet in RAM, publishes it at QoS 1,
waits for MQTT PUBACK, and then waits for a version-1 application ACK. The ACK
transaction is RAM-only and correlated by `recordedAt`. `app_main()` sends one
simulated three-reading packet and stops MQTT. There is no durable queue,
reboot recovery, retry scheduler, or dead-letter storage. The three readings
are demonstration values; no sensor acquisition driver is present.

## Backend contract boundary (blocking)

The Backend's current MQTT ingress implementation accepts exactly:

```json
{
  "version": 1,
  "recordedAt": "2026-10-29T12:00:00.000Z",
  "readings": [{ "metric": "temp_ambient_1", "value": 21.9 }]
}
```

- Publish topic: `devices/{deviceId}/telemetry`, QoS 1.
- ACK topic: `devices/{deviceId}/ack`, QoS 1 subscription.
- ACK envelope: `{ "version": 1, "recordedAt": "...", "outcome": "DONE" | "DROP", "reason"?: "...", "rejected"?: [...] }`.
- The accepted packet is strict: no extra fields, including `deviceId`, `eventId`,
  `messageId`, or MQTT `packetId`.
- ACK correlation in the Backend simulator is exact topic + version + `recordedAt`
  + terminal outcome. The current Backend contract has no packet/message identity.

The Backend protocol document explicitly says that its current implementation
description is not a finalized physical-firmware contract. The electronic
integration guide still has unanswered Phase 1 and Phase 2 questions. There is
also a concurrency conflict: the guide says to send live packets while a backlog
packet is awaiting ACK, while the current simulator and timestamp correlation
model support one unacknowledged packet per device.

Firmware must not add an ID field, choose a message ID format, change the ACK
shape, or publish concurrent packets until the Backend and firmware owners agree
on the contract and update both sides together. A local queue record handle may
be used internally, but it must never be serialized as a wire `messageId` by
assumption. Under the existing version-1 contract, `recordedAt` is the only
application correlation field; that is insufficient to meet the requested
message-identity guarantee when timestamps collide. Therefore the durable queue
and transport protocol must meet at an explicit adapter interface, and the
end-to-end delivery adapter remains blocked on this agreement.

## Delivery state machine

The host-tested lifecycle transition helper models these states:

| State | Meaning | Recovery rule |
|---|---|---|
| CREATED | Batch exists in RAM; no durable guarantee | Never publish. A reset may lose it. |
| PERSISTED | Complete immutable packet and local record handle committed | Recover and publish after reboot. |
| PUBLISHING / WAITING_FOR_PUBACK | One transport attempt is in progress | Reset/disconnect returns it to retry; retain original bytes. |
| WAITING_FOR_BACKEND_ACK | Broker PUBACK received; application outcome is pending | Retain record. PUBACK is not completion. |
| RETRY_PENDING | Publish failed, connection dropped, or application ACK timed out | Retry the same persisted bytes and identity after bounded backoff. |
| COMPLETED | Matching terminal DONE durably committed | Never publish again after recovery. |
| REJECTED | Matching terminal DROP durably committed | Preserve original packet and rejection diagnostics. |
| DEAD_LETTER | Rejected record retained for diagnosis/operator action | Never retry automatically. |

Only a valid terminal application outcome may move a record to COMPLETED or
REJECTED. A valid DROP is not success. Completion must be committed before the
application reports success. If power is lost after Backend persistence but
before the local completion commit, the packet can be replayed; Backend
idempotency is therefore required. The intended guarantee is durable
at-least-once delivery plus Backend idempotency, not exactly-once delivery.

The transition helper is deliberately separate from storage and MQTT. Its
caller must commit every state change before performing an action that depends
on that state. The helper does not itself make transitions durable.

`greenhouse_telemetry_protocol_adapter.h` defines the boundary between a
queue-owned opaque record handle and a Backend-specific wire adapter. The queue
does not dictate an ID encoding; the adapter owns packet encoding, ACK parsing,
and exact-record matching. No concrete adapter is registered while the
cross-repository wire contract remains unapproved.

## Storage evaluation

The configured board target is ESP32 with 4 MiB flash. The current partition
table has a 1,500 KiB factory application and only a 24 KiB NVS partition; no
telemetry data partition exists. The current application image is 0xEEB80 bytes,
leaving 0x88480 bytes in the factory app partition.

| Option | Advantages | Limitations for this queue |
|---|---|---|
| NVS | Transactional key/value updates, recovery after interrupted writes, built-in wear distribution | IDF recommends it for many small values; a 16 KiB packet is a large blob. Per-record state rewrites and thousands of keys add overhead. The existing 24 KiB partition is unusable for the required backlog. |
| SPIFFS | Built into ESP-IDF; simple file API | IDF documentation warns about long garbage-collection pauses near capacity and possible filesystem corruption after power loss during operations. Not selected for the reliability-critical queue. |
| FATFS + wear levelling | Built-in ESP-IDF support; file-sized payloads fit naturally; wear-levelling layer distributes erase cycles | FAT metadata still needs crash-safe journal/recovery logic. Wear levelling alone does not make multi-file updates atomic. Every write/rename/compaction boundary needs fault injection. |
| Raw flash through ESP-IDF Wear Levelling | Append-only records, explicit commit markers/CRC, sector generations, and controlled compaction; WL rotates erase activity and maintains redundant metadata | Requires a purpose-built journal and careful recovery/garbage-collection tests. The queue must not erase sectors containing pending records. |

The selected design candidate is a dedicated data partition accessed through
ESP-IDF's Wear Levelling block API, with an append-only journal above it. Each
record contains a format version, private local sequence, payload length, CRC,
the exact immutable serialized packet, and a commit marker programmed last. A
record is visible only after the full payload and integrity data are written and
the commit marker validates. State changes are separate append-only journal
entries that reference the local sequence; they never rewrite the original
packet. Sector headers carry generation/checkpoint metadata with redundant
copies. Recovery scans committed records and state entries, ignores torn tails,
and reconstructs pending/dead-letter state. Compaction copies live records to
new sectors, verifies them, commits a new generation, and only then releases
old sectors. Never erase a sector containing a pending record.

The custom partition should use the standard `data,fat` subtype so the IDF
Wear Levelling component can locate it by label; firmware accesses it as a block
device and does not mount a FAT filesystem. This keeps FAT directory and
allocation-table recovery outside the queue correctness path. ESP-IDF's WL layer
rotates erase activity and keeps redundant state metadata, but it does not
replace the queue's own record CRC, commit marker, or crash recovery logic. This
design still requires host fault injection and repeated physical power removal
on the target ESP32 before production claims are made.

## Capacity envelope

The current app partition ends at 0x187000. A proposed 2.25 MiB queue partition
would start at 0x187000 and end at 0x3C7000, leaving 228 KiB at the end of the
4 MiB flash for alignment/future layout changes. The queue must enforce both a
record-count limit and a byte budget; never overwrite the oldest unacknowledged
record. A preliminary 1.5 MiB payload budget gives these theoretical limits
before filesystem metadata, journal records, and safety reserve:

| Serialized packet size | Approximate records | Retention at 15-second sampling |
|---:|---:|---:|
| 512 bytes | 3,072 | 12.8 hours |
| 1 KiB | 1,536 | 6.4 hours |
| 4 KiB | 384 | 1.6 hours |
| 16 KiB | 96 | 24 minutes |

Actual capacity will be lower after metadata, retry/dead-letter records,
filesystem reserve and compaction space. These figures are sizing bounds, not a
claim about measured filesystem capacity. Queue-full behavior is to reject the
new enqueue with a visible capacity error, retain all existing pending records,
and raise a high-water/full diagnostic. Acquisition must pause or report a
missed sample until an explicit product policy chooses another behavior.

## Retry, ACK and callback boundary

- One application packet in flight per device until the Backend agrees to
  stronger packet identity and concurrency semantics.
- QoS 1 MQTT packet identifiers are transport-only and are never application
  record identifiers.
- Subscribe to the device ACK topic and require successful SUBACK before
  publishing telemetry.
- The MQTT callback copies a complete bounded ACK into an owned FreeRTOS queue;
  it does not parse deeply, block on storage, or retain MQTT event-buffer pointers.
- The delivery task validates topic, protocol version, outcome, correlation and
  any required timestamp consistency, then commits the terminal queue state.
- DONE completes only the matching record. DROP moves only the matching record
  to durable dead-letter state with safe rejection details. Unknown, malformed,
  duplicate, late and mismatched ACKs leave queue contents unchanged.
- Retries use bounded exponential backoff with jitter and preserve the original
  packet bytes. The existing Backend guide proposes 5, 10, 20, 40, then 60
  seconds with ±25% jitter and a 60-second ACK timeout; these values remain
  subject to firmware/Backend alignment.

## Crash boundaries to verify

| Power-loss point | Required recovered result |
|---|---|
| Before first durable commit | No packet is publishable. |
| During packet write | Torn/uncommitted journal record is ignored; never publish it. |
| After packet commit, before publish | Original packet is pending and publishable. |
| During publish / before PUBACK | Original packet remains pending for retry. |
| After PUBACK, before Backend processing | Original packet remains pending. |
| After Backend commit, before ACK delivery | Original packet remains pending and may be replayed safely. |
| After ACK received, before local terminal commit | Replay is allowed; Backend idempotency handles it. |
| During DONE commit | Recovery must resolve to pending or completed, never a corrupt/other record. |
| During DROP/dead-letter commit | Original packet and rejection metadata remain recoverable. |
| During compaction | Old or new journal is recoverable; no committed pending record disappears. |

## Validation status and remaining work

The host suite currently exercises packet serialization, the existing version-1
ACK parser/correlation, reconnect backoff, and the new pure lifecycle transition
rules. The protocol adapter boundary is declared, but has no production
implementation yet. The persistent queue, storage fault-injection harness,
delivery task, and physical acceptance run are not yet implemented. No ESP32
hardware test has been performed.

Before wire delivery can be completed, Backend and firmware owners must agree
on packet identity (whether to add a stable packet ID and how Backend idempotency
will use it), ACK correlation/schema, one-in-flight versus live-plus-backlog
concurrency, MQTT 5 session behavior in the ESP-IDF client, metric profiles,
clock holdover, flash capacity/full policy, and firmware/provisioning details.
