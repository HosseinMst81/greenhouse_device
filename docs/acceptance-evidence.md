# Firmware mission requirement-to-evidence matrix

Status reflects repository, host, ESP-IDF build and physical ESP32 evidence
collected on 2026-12-14. `PASS` applies only to the stated verification layer;
it does not imply production sensor or fault-campaign acceptance.

| Phase / requirement | Status | Evidence and remaining limitation |
| --- | --- | --- |
| 0. Repository and PR audit | PASS | Audited the firmware tree, ESP-IDF configuration, partition table, components, host tests and the complete 25-file PR #3 diff. The branch already contained a two-bank journal and delivery task. |
| 0. Hardware identity | PASS | Read-only `esptool chip-id` and `flash-id` identify ESP32-D0WD-V3 revision v3.1, 40 MHz crystal and 4 MiB Flash. Carrier-board model and sensor wiring remain unknown. |
| 0. Baseline build before edits | PASS | Reconstructed commit `909b02d` in an isolated worktree and completed an ESP-IDF 6.1.1 target build with the checked-in TLS-enabled defaults. Baseline image: `0x1049e0` bytes, 32% free in the 1.5 MiB factory partition. |
| 1. Backend Protocol v2 envelope | PASS | Compared against `origin/integration` commit `1e118c8e`, `backend/doc/Telemetry-Protocol-v2.md` and the Backend telemetry schema. Firmware emits v2, UUIDv4, UTC `recordedAt`, 1–32 finite readings, strict JSON and a 16 KiB maximum. |
| 1. Immutable identity and retries | PASS | UUIDv4 is generated once before enqueue; messageId is persisted in journal metadata; retries read the original serialized bytes. Host tests cover generated UUID shape, identity distinction and persistence. |
| 1. ACK correlation and terminal semantics | PASS | ACK parser validates v2, UUIDv4, outcome, timestamp, optional reason and per-reading rejection enums. The delivery task matches exact messageId. PUBACK remains non-terminal. |
| 2. Delivery state machine | PASS | Explicit persisted, publishing, PUBACK-wait, Backend-ACK-wait, retry, completed, dropped and expired states; host transition and recovery tests pass. |
| 3. Flash journal format | PASS (host) | Two-bank append-only journal, CRCs, event and bank commit markers, messageId metadata, interrupted-tail handling and compaction are implemented and host-tested. ESP-IDF Wear Levelling build passes. |
| 3. DROP diagnostics | PASS (host) | Only the bounded DROP reason code is retained; raw ACK JSON is discarded. Host tests verify bounded reason recovery and terminal record reclamation. |
| 3. Queue capacity | PASS (host) | Admission reserves space for the terminal state event for every pending record. Host tests cover slot-full and byte-full behavior without overwriting existing records. |
| 3. Physical Flash durability | PASS (reboot recovery) | Read-only backup preserved the 0x270000-byte telemetry partition. After the 15-second run, flashing the 60-second image recovered 13 pending and 6 completed records from Flash. No brownout/power-cut test or erase-endurance test was performed. |
| 4. MQTT delivery engine | PASS (physical run) | Root cause was an unconditional commissioning validation publish made with the already-active operational Device credential. Backend correctly denied `/validation`; EMQX `authorization.deny_action=disconnect` closed the session. Firmware now gates validation behind default-off `CONFIG_GREENHOUSE_MQTT_RUN_COMMISSIONING_VALIDATION`. Both physical runs skipped validation, connected over verified TLS, received ACK-topic SUBACK, and showed no subsequent transport EOF or disconnect. |
| 4. MQTT authorization | PASS (physical run) | The existing active Device credential received QoS 1 SUBACK for its exact `/ack` topic and successfully published telemetry to its exact `/telemetry` topic. EMQX showed no post-fix authorization denial. Backend security rules were not changed. A stale local adapter process (PID 42996) held two Redis `gh:ack` entries without an EMQX socket; after SIGTERM it released the pending entries, and the active adapter (PID 79195) continued publishing ACKs. PID 42996 remained alive with only its Redis socket; cleanly stop it from its original development terminal before another adapter is started. |
| 5. Sensor acquisition | PASS (synthetic physical run) | Automatic task produced 19 consecutive 15-second cycles and 15 consecutive 60-second cycles on the ESP32. All 34 batches contained the three required metrics, passed validation and were persisted. Measurements are synthetic; no physical sensor acquisition is claimed. |
| 5. Device diagnostics | PASS (physical run) | Serial logs show firmware/build, provider, effective interval, journal capacity/occupancy, Wi-Fi, TLS/MQTT state, each sample's three values and timestamp, message/record IDs, Flash admission, publish/QoS, PUBACK, terminal ACK and journal retirement. |
| 6. Credentials and TLS | PASS (physical run) | Existing Device identity and credential were reused. Both profiles logged TLS with certificate verification, connected to the broker, and reached the local Backend `/livez` endpoint with HTTP 200. Credentials remain local and ignored. |
| 7. Host protocol and journal tests | PASS | `tests/host/run.sh` passes runtime SNTP, expiration ordering, durable journal/recovery/capacity/compaction, sampling schedule, complete sensor batch, synthetic provider and automatic-startup checks. |
| 7. ESP-IDF build and profile selection | PASS | ESP-IDF 6.1.1 builds the current default configuration and both synthetic profiles. The 15-second and 60-second generated `sdkconfig` files, generated `sdkconfig.h` values and linked ELF interval markers were each checked. Both profile binaries fit the 1.5 MiB factory partition with 36% free. |
| 8. Physical acceptance | PASS (requested pipeline; 09:12:18 UTC snapshot) | ESP32-D0WD-V3 v3.1 / 4 MiB Flash: 19 samples at 15 seconds and 28 at 60 seconds; 47 batches durably admitted; at least 54 MQTT publishes/PUBACKs (41 captured in monitor logs plus 13 post-monitor Backend deliveries); 47 Backend receipts, 141 accepted measurements, 47 `DONE` terminal ACKs and 47 journal retirements. Redis ACK consumer pending count is zero. The device remains connected with zero in-flight/enqueued/dropped broker messages and no post-fix disconnects. Power-cut, brownout and physical sensor tests remain outside this synthetic pipeline result. |
| 9. Documentation | PASS (software workflow) | Root README, component guide, commissioning guide, hardware bring-up, storage/delivery architecture, acceptance matrix and physical acceptance runbook document provider selection, profile commands, journal behavior and the hardware evidence still required. Actual wiring and GPIO tables remain unavailable until the carrier board and sensors are identified. |
| 10. PR and Issue review | PENDING | PR #3 is the existing feature branch review target. Update it and Issue #4 with the final commit and evidence. No merge is authorized or performed. |

## Final acceptance gates

| Acceptance dimension | Status |
| --- | --- |
| Protocol v2 design and implementation | PASS |
| Host-test complete | PASS |
| ESP-IDF firmware build complete | PASS for default, 15-second and 60-second profiles |
| Persistent queue implementation | PASS in host tests and physical reboot recovery; brownout/power-cut durability remains untested |
| Hardware identity | PASS for ESP32-D0WD-V3 v3.1 and 4 MiB Flash |
| Sensor hardware integrated | BLOCKED |
| Automatic synthetic telemetry on physical ESP32 | PASS (19 x 15-second; 28 x 60-second cycles) |
| Physical fault/power-loss campaign | NOT TESTED |
| Physical sensor integration | BLOCKED (no verified sensor models or wiring) |
| Ready for controlled Prototype deployment | NO |

The automatic synthetic telemetry pipeline passed on the physical ESP32. A
controlled Prototype using physical environmental measurements remains blocked
on identified and wired sensors, calibration, and the remaining physical
power-loss/fault acceptance campaign.
