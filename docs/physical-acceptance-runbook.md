# Physical ESP32 acceptance runbook

This runbook is the repeatable test procedure for a provisioned device and the
Backend `integration` environment. The 2026-12-14 synthetic telemetry run is
recorded at the end; power-loss and physical sensor tests remain open.

## Verified bench baseline

| Item | Observed value |
| --- | --- |
| ESP32 silicon | ESP32-D0WD-V3, revision v3.1 |
| Crystal | 40 MHz |
| Flash | 4 MiB detected by `esptool flash-id` |
| Serial adapter path | `/dev/cu.usbserial-210` (re-discover before use) |
| ESP-IDF | 6.1.1 |
| Firmware image | `build/greenhouse_device.bin`, build commit recorded with each test |
| Carrier-board model/revision | Unknown; confirm from the physical board label/schematic |
| Sensor reported by operator | AM2301/DHT21; DATA reported connected to board label D4 |
| Configured sensor GPIO | GPIO4 (assumes the common ESP32 DevKit D4-to-GPIO4 mapping; board model/pinout not confirmed) |
| Optional GPIO output | Disabled by default; GPIO13 candidate pending carrier-board and indicator-circuit verification |

The chip and Flash probes were read-only. They did not flash firmware or verify
the physical sensors. Re-discover the serial port before every session; the path
can change when the board is reconnected.

The firmware now includes an AM2301/DHT21 RMT driver. The current local ignored
profile selects the physical provider, GPIO4, 60-second sampling, verified TLS
to `MCBs-MacBook-Pro.local:8883`, Backend liveness at `MCBs-MacBook-Pro.local:3001`, and leaves the
GPIO output bench and commissioning-only validation exchange disabled. The
actual board label mapping and sensor supply/pull-up still need to be confirmed.

## 1. Build and host checks

From the firmware repository root, after activating ESP-IDF 6.1.1:

```bash
source "$HOME/.espressif/tools/activate_idf_v6.1.1.sh"
idf.py --version
idf.py -B build-acceptance build
tests/host/run.sh
idf.py -B build-acceptance size
idf.py -B build-acceptance size-components
idf.py -B build-acceptance partition-table
scripts/configure-telemetry-profile.sh 15
scripts/configure-telemetry-profile.sh 60
idf.py -B build-dev-15s size
idf.py -B build-dev-60s size
git diff --check
```

Expected results: ESP-IDF reports 6.1.1, all host suites print PASS, the clean
default build uses TLS with certificate verification, and the application fits
the 1.5 MiB factory partition. Record the exact `greenhouse_device.bin` byte
count, the `size` output, static DRAM usage, and free bytes in the factory app
partition in the acceptance report. Both development-profile ESP32 builds must
also complete and each ELF must contain its selected interval marker. The
expanded host suite injects partial writes at the journal event header, payload,
padding and commit-marker boundaries for both enqueue and state transitions.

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

Build and flash one profile at a time. The helper preserves the existing local
Device credentials in the profile-specific ignored `sdkconfig.dev-*` file:

```bash
scripts/configure-telemetry-profile.sh 15
idf.py -B build-dev-15s -p /dev/cu.usbserial-210 flash monitor
# After collecting 10 consecutive 15-second cycles and closing the monitor:
scripts/configure-telemetry-profile.sh 60
idf.py -B build-dev-60s -p /dev/cu.usbserial-210 flash monitor
```

The profile helper explicitly disables the one-time commissioning validation
exchange because these tests reuse the already commissioned Device's active
operational credential. Enable `CONFIG_GREENHOUSE_MQTT_RUN_COMMISSIONING_VALIDATION`
only when installing a validation-only credential from the provisioning flow;
the Backend correctly rejects validation-topic publishes made with an active
operational credential.

Confirm these milestones in the serial output:

1. The telemetry partition mounts and the journal recovers without error.
2. Wi-Fi obtains an IP address.
3. SNTP reports UTC synchronization.
4. MQTT establishes a TLS session with the provisioned Device identity.
5. Commissioning validation runs only when
   `CONFIG_GREENHOUSE_MQTT_RUN_COMMISSIONING_VALIDATION` is enabled for a
   validation-only credential. For the already-active operational Device used
   in this test, the firmware logs that validation is skipped.
6. The telemetry task subscribes to `devices/{deviceId}/ack` at QoS 1 and logs
   `Backend ACK subscription is active after successful SUBACK`.
7. The firmware logs `Physical sensor provider=AM2301_DHT21_PHYSICAL`, the
   effective interval, and the compiled interval marker. The first acquisition
   occurs after one full interval. Each successful sample must show finite
   `temp_ambient_1` and `humidity_ambient_1` values, `co2_level=not-connected`,
   `validation=PASS`, and then a Flash-persisted record ID and message ID.

The production Kconfig default remains no provider, while the current local
profile opts into the physical AM2301. A valid AM2301 cycle contains two readings
(temperature and humidity); it deliberately omits CO₂. A separate CO₂ sensor is
needed before that metric can be reported. Missing, invalid, stale, non-finite or
checksum-failed readings must never be recorded as valid. Only complete valid
batches are submitted through `greenhouse_telemetry_submit_batch()`.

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

The operator identified the temperature/humidity sensor as AM2301/DHT21 and
reported its DATA wire connected to the board label D4. The current local
profile provisionally maps D4 to GPIO4; the exact carrier-board model/pinout is
not yet confirmed. During the 2026-12-25 live run, GPIO4 read high while idle,
but the RMT receiver returned one zero-duration symbol and no valid AM2301
frame. The sampler rejected the cycle and did not enqueue fake or partial data.

Before accepting another run, record the board manufacturer/model and exact D4
mapping, confirm sensor VCC, common GND, and a DATA pull-up to 3.3 V (typically
4.7–10 kΩ unless the module already includes one). Do not pull DATA up to 5 V.
Record the sensor measurement range, accuracy, resolution, response time and
calibration method. The AM2301 provides temperature and relative humidity only;
the baseline CO₂ metric still requires a separate actual NDIR CO₂ sensor.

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

Do not mark full hardware acceptance complete until all required fault
scenarios, sensor comparisons and power-interruption tests have actual recorded
evidence. The synthetic pipeline result below covers the narrower firmware
mission scope.

## 9. Recorded synthetic telemetry run — 2026-12-14

The connected board was ESP32-D0WD-V3 revision v3.1 with 4 MiB Flash at
`/dev/cu.usbserial-210`. The existing commissioned Device identity and key were
reused. A read-only backup of the full 0x270000-byte telemetry partition was
saved before flashing; the backup began with the v3 `BQTG` journal header. The
flash command wrote only the bootloader, partition table (unchanged) and
application image; it did not write the telemetry partition.

| Evidence | 15-second profile | 60-second profile | Combined |
| --- | ---: | ---: | ---: |
| Effective interval observed in firmware | 15 s | 60 s | Both exact |
| Consecutive acquisition cycles | 19 | 28 | 47 |
| Complete three-reading batches admitted to Flash | 19 | 28 | 47 |
| MQTT publish attempts accepted by client | 7 | At least 47 (34 captured plus 13 after monitor exit) | At least 54 |
| Broker PUBACKs | 7 | At least 47 | At least 54 |
| Backend packet receipts | 7 | 40 new receipts | 47 |
| Accepted measurement rows | 21 | 120 new measurements | 141 |
| Terminal `DONE` ACKs received | 6 | 41 (includes one delayed ACK from profile A) | 47 |
| Journal records retired | 6 | 41 | 47 |

The 15-second monitor captured 16 of the 19 cycles; three more completed while
the board continued running between monitor sessions. The next boot recovered
13 pending and 6 completed records from the telemetry journal, proving pending
record recovery across the profile flash/reboot. The 60-second monitor captured
15 cycles; 13 more completed after that monitor exited. PostgreSQL confirms
19 acquisition timestamps exactly 15 seconds apart and 28 exactly 60 seconds
apart. The monitor captured 41 publish/PUBACK pairs; 13 more successful
post-monitor deliveries are confirmed by the final Backend receipt count. The
at-least-54 publish/PUBACK total includes seven retries. The Backend committed
47 unique packet receipts, each with exactly three accepted measurements.
Every receipt has terminal outcome `DONE`. Seven duplicate or delayed ACKs were
observed and ignored by exact messageId correlation; they did not retire the
wrong record. The final database snapshot at 2026-12-14 09:12:18 UTC contained
47 receipts and 141 measurements; the Redis ACK consumer group had zero pending
entries, and EMQX showed the Device connected with zero in-flight, enqueued or
dropped messages.

The initial MQTT disconnect root cause was an unconditional commissioning
validation publish made with the already-active operational Device credential.
The Backend correctly denies `/validation` to an active `DEVICE` credential,
and EMQX was configured to disconnect clients on authorization denial. The
firmware now gates that one-time exchange behind the default-off
`CONFIG_GREENHOUSE_MQTT_RUN_COMMISSIONING_VALIDATION` option. Both development
profiles disabled it. No transport EOF, MQTT disconnect or post-fix authorization
denial appeared during the two physical runs; the device remained connected.

The local Backend runtime also had a stale duplicate MQTT adapter (PID 42996)
with a Redis connection but no EMQX socket. Its ACK publisher consumer held
pending `gh:ack` entries. SIGTERM caused it to release those entries; the active
adapter (PID 79195) remained connected to EMQX and the Redis ACK consumer group
returned to zero pending entries. PID 42996 did not exit after SIGTERM and still
has a Redis-only socket, but its ACK consumer stopped refreshing pending entries;
the active adapter handled the backlog. It should be stopped cleanly from its
own development terminal before another Backend adapter is started. Backend
source and security rules were not modified.

This run verifies the requested synthetic telemetry pipeline on real ESP32
hardware. It does not verify physical sensors, calibration, brownout/power-cut
recovery, erase endurance, or the remaining fault-injection campaign.
