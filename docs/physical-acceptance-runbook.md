# Physical ESP32 acceptance runbook

This runbook is the repeatable test procedure for a provisioned device and the
Backend `integration` environment. It records the current baseline and leaves
hardware-only results unmarked until someone runs the corresponding test.

## Verified bench baseline

| Item | Observed value |
| --- | --- |
| ESP32 silicon | ESP32-D0WD-V3, revision v3.1 |
| Crystal | 40 MHz |
| Flash | 4 MiB detected by `esptool flash-id` |
| Serial adapter path | `/dev/cu.usbserial-10` at the time of probe |
| ESP-IDF | 6.1.1 |
| Firmware image | `build/greenhouse_device.bin`, build commit recorded with each test |
| Carrier-board model/revision | Unknown; confirm from the physical board label/schematic |
| Sensors and wiring | Unknown; no sensor driver or GPIO assignment is present |

The chip and Flash probes were read-only. They did not flash firmware or verify
the physical sensors. Re-discover the serial port before every session; the path
can change when the board is reconnected.

## 1. Build and host checks

From the firmware repository root:

```bash
source "$HOME/.espressif/tools/activate_idf_v6.1.1.sh"
idf.py --version
tests/host/run.sh
idf.py fullclean build
idf.py size
git diff --check
```

Expected results: ESP-IDF reports 6.1.1, both host test executables print PASS,
the ESP32 build completes, the application fits the 1.5 MiB factory partition,
and `git diff --check` reports no whitespace errors.

## 2. Confirm the board before flashing

```bash
ls /dev/cu.*
python -m esptool --port /dev/cu.usbserial-XXXX chip-id
python -m esptool --port /dev/cu.usbserial-XXXX flash-id
```

Confirm the detected chip is ESP32-D0WD-V3 revision v3.1 and Flash is at least
4 MiB. Record the board vendor/model and revision from its own label or
schematic. Preserve a backup of any telemetry partition that may contain
valuable records before installing a firmware with journal format v3; existing
v2 banks are intentionally not erased or migrated by this firmware.

Do not connect sensors until their model, operating voltage, interface, pinout,
pull-ups and power requirements are documented. Do not use the simulated test
batch on a production Backend device.

## 3. Provision and configure

Obtain the Device UUID, raw Device API key, broker hostname/port and CA chain
from the Backend provisioning workflow. Configure them locally through
`idf.py menuconfig`. Keep the API key and Wi-Fi password out of source control,
logs, issue comments and test evidence. Keep TLS certificate verification
enabled. Confirm that the broker grants this Device only its own telemetry
publish and ACK subscribe topics.

Before flashing, check that the telemetry partition contains no v1 records that
must still be delivered. A v1 bank causes v2 journal initialization to fail
closed; it is not silently erased. If the old queue cannot be drained, retain a
partition image and resolve the migration before proceeding.

## 4. Flash and commission

```bash
idf.py -p /dev/cu.usbserial-XXXX flash monitor
```

Confirm these milestones in the serial output:

1. The telemetry partition mounts and the journal recovers without error.
2. Wi-Fi obtains an IP address.
3. SNTP reports UTC synchronization.
4. MQTT establishes a TLS session with the provisioned Device identity.
5. The commissioning validation exchange completes, if enabled for this
   Backend environment.
6. The telemetry task subscribes to `devices/{deviceId}/ack` at QoS 1 and logs
   `Backend ACK subscription is active after successful SUBACK`.
7. If no sensor provider is configured, periodic acquisition remains disabled.
   For a connected simulator test, explicitly enable
   `CONFIG_GREENHOUSE_TELEMETRY_ENABLE_SIMULATED_SENSORS` and verify that logs
   identify the provider as `DETERMINISTIC_SIMULATION`.

The normal configuration keeps simulated sampling disabled. A physical sensor
provider must supply the complete required metric set and report unavailable,
invalid and stale readings explicitly. Only complete valid batches are submitted
through `greenhouse_telemetry_submit_batch()`.

## 5. Verify Backend persistence and terminal ACK

Capture the `messageId` from the non-secret telemetry log. Query the device
measurement endpoint with the provisioned Device API key held in a local
environment variable:

```bash
curl --fail --silent --show-error \
  -H "X-API-Key: ${DEVICE_API_KEY}" \
  "${BACKEND_URL}/api/v1/measurements?from=${FROM_UTC}&to=${TO_UTC}&limit=100"
```

The API returns measurements belonging to the authenticated Device, with
pagination fields. Verify each metric, numeric value and `recordedAt` against
the actual sensor capture. The device log must show broker PUBACK followed by a
matching application `DONE` before the local record is completed.

For database-level evidence, an authorized Backend operator can run:

```sql
SELECT device_id, message_id, protocol_version, recorded_at, terminal_outcome
FROM telemetry_packet_receipts
WHERE device_id = :device_id AND message_id = :message_id;

SELECT device_id, metric, value, recorded_at
FROM measurements
WHERE device_id = :device_id AND recorded_at = :recorded_at
ORDER BY metric;
```

The receipt must be scoped to the authenticated Device and carry protocol
version 2. A replay of the same `messageId` and exact payload must return the
same terminal outcome without creating duplicate measurements. Reusing that
`messageId` with a different payload must produce `IDEMPOTENCY_CONFLICT` and a
durable local DROP record.

## 6. Fault and recovery campaign

Run each case with a known pending `messageId`. Inspect the queue state after
each case and record serial logs plus Backend receipt/measurement evidence.

| Scenario | Procedure | Required result |
| --- | --- | --- |
| SNTP unavailable at startup | Block DNS or outbound UDP/123 during startup, then restore it | Background retries follow the bounded 5-second-to-5-minute backoff; trusted UTC becomes available without reboot |
| Wi-Fi loss | Disconnect the access point while samples are submitted | New records remain committed; no existing pending record is overwritten |
| Four-hour network outage | Keep the ESP32 powered, enable a verified sensor provider, block Broker/Backend delivery for four hours | At 60-second sampling, 240 complete batches are durably queued; no pending record is overwritten |
| Power loss | Remove board power after known committed records exist, then reboot | No samples are claimed during the outage; committed records recover and delivery waits for trusted UTC |
| Broker loss | Stop/restrict the broker, submit samples, then restore it | Reconnect and retry preserve the original packet bytes and `messageId` |
| Expiry while broker is offline | Keep trusted UTC synchronized, disconnect the broker through a packet's 24-hour deadline, then restore it | Packet becomes terminal `EXPIRED` while disconnected, is reclaimed by compaction, and is never published after reconnect |
| Backend ACK delay | Allow broker PUBACK but delay/drop the terminal ACK | Record remains pending after PUBACK; retry reuses the same `messageId` |
| DONE | Deliver a matching v2 `DONE` | Completion transition is committed before record reclamation |
| DROP | Deliver a matching v2 `DROP` with packet and per-reading reasons | Terminal `DROPPED` state and bounded reason survive reboot; record is reclaimable during compaction; raw ACK JSON is not retained |
| Wrong messageId | Deliver a valid ACK for a different UUIDv4 | Current record remains pending |
| Duplicate ACK | Deliver the same terminal ACK twice | First terminal transition wins; duplicate does not corrupt queue state |
| Malformed ACK | Send invalid JSON, unsupported version, unknown fields or invalid rejection enums | ACK is ignored; record remains pending |
| Reboot | Reset with a packet pending after PUBACK | Journal recovers and retries the exact original serialized packet |
| Interrupted append | Cut power during record and state-event writes | Only fully committed, CRC-valid events are recovered |
| Interrupted compaction | Cut power before and after new-bank commit | Either old or new committed bank is selected; active pending records survive and terminal records remain retired |
| Queue full | Fill the journal to its byte or record limit | New submission returns an explicit capacity error; pending data remains intact |

Use a controllable power supply for power interruption. Do not simulate power
loss by resetting the MCU if the test is intended to validate the Flash write
boundary. Repeat interrupted-write tests across append header, payload, commit,
new-bank header, snapshot events and new-bank commit.

## 7. Sensor acceptance

This phase is blocked until the actual sensors and wiring are identified. Record
the manufacturer/model, supply voltage, bus, GPIO assignments, pull-ups,
measurement range, accuracy, resolution, response time and calibration method.
The required baseline is temperature, relative humidity and actual NDIR CO₂.
VOC-derived eCO₂ is not accepted as actual CO₂ concentration.

For each sensor, compare at least three stable readings against a calibrated
reference instrument over its intended operating range. Disconnect or fault the
sensor and verify the driver reports an explicit error; it must never substitute
zero or a simulated value. Confirm sensor sampling does not block MQTT event
processing and that invalid values never enter the telemetry queue.

## 8. Acceptance record

For every run, save the date, board/module revision, detected Flash size,
firmware commit, binary SHA-256, ESP-IDF version, partition-table hash, sensor
models, wiring revision, supply voltage, broker environment, test scenario,
observed `messageId`, serial log excerpt with credentials removed, Backend
receipt/measurement query result, queue state and PASS/FAIL/BLOCKED outcome.

Do not mark physical acceptance complete until all required fault scenarios,
sensor comparisons and power-interruption tests have actual recorded evidence.
