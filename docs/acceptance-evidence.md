# Firmware mission requirement-to-evidence matrix

This matrix is refreshed against `origin/main` at `cf4c605` and the Backend
Protocol v2 contract. Historical bench evidence is retained with its original
scope. Verification of the new host fault-boundary regression cases and a clean
build from this branch must be recorded before this change is considered fully
verified. `PASS` applies only to the stated verification layer.

## 2026-12-25 live integration follow-up

| Area | Observed result |
| --- | --- |
| ESP-IDF build | PASS; physical AM2301 profile, 1,032,640-byte app image, 34% free in the factory partition. |
| Flash safety | PASS; only app-image sectors were changed, with the last changed sector below `0x110000`. The telemetry partition starts at `0x190000` and was not erased or rewritten. |
| Broker endpoint and TLS | PASS; EMQX is healthy at `10.51.7.113:8883`; server certificate now contains IP SAN `10.51.7.113`, and the existing Root CA verifies the chain. ESP32 remains configured for TLS certificate verification. |
| Backend liveness | PASS; `http://10.51.7.113:3001/livez` returns HTTP 200. |
| Device commissioning | PASS; the validation-only `connectivity_check` reached the Backend Gateway, the Device and credential changed to `ACTIVE`, and the validation session was invalidated before an operational reconnect. |
| MQTT authorization | PASS; the operational Device received QoS 1 SUBACK for its exact `/ack` topic. The Gateway has QoS 1 subscriptions for `devices/+/validation` and `devices/+/telemetry`. |
| Startup orchestration | PASS; a code path now waits for background SNTP recovery before attempting a configured one-time commissioning exchange. The final local profile disables that exchange because the Device is already active. HTTP liveness no longer depends on SNTP completion. |
| AM2301 target-board acquisition | BLOCKED; GPIO4 reads high while idle, but each hardware request produces one zero-duration RMT symbol and no valid sensor frame. No physical measurement was admitted or sent. D4-to-GPIO mapping and sensor power/ground/pull-up remain unverified. |
| Backend adapter runtime | PASS for this session; the local MQTT Adapter was restarted with a process-only `MQTT_BROKER_URL` override to the permanent broker IP. Backend source and `.env` were not modified; the checked-in local `.env` still needs an authorized persistent configuration update before a future adapter restart. |

The final local firmware profile uses physical AM2301 acquisition on the
provisional GPIO4 mapping, 60-second sampling, TLS to `10.51.7.113:8883`, HTTP
liveness at `10.51.7.113:3001`, no synthetic readings, no GPIO output bench test,
and no commissioning-only validation. The previously existing telemetry
journal recovered with 63 completed records and zero pending records.

| Phase / requirement | Status | Evidence and remaining limitation |
| --- | --- | --- |
| 0. Repository and PR audit | PASS | Current `main` is `cf4c605` (merge of PR #5). PR #3 is merged at `356add9`; PR #5 adds periodic acquisition. This task uses a dedicated worktree and branch based on the current `origin/main`. |
| 0. Hardware identity | PASS | Read-only `esptool chip-id` and `flash-id` identify ESP32-D0WD-V3 revision v3.1, 40 MHz crystal and 4 MiB Flash. Carrier-board model and sensor wiring remain unknown. |
| 0. Baseline build before edits | PASS | Reconstructed commit `909b02d` in an isolated worktree and completed an ESP-IDF 6.1.1 target build with the checked-in TLS-enabled defaults. Baseline image: `0x1049e0` bytes, 32% free in the 1.5 MiB factory partition. |
| 1. Backend Protocol v2 envelope | PASS | Compared with `backend/doc/Telemetry-Protocol-v2.md`: telemetry and ACK topics are device-scoped, both use QoS 1, v2 requires UUIDv4 `messageId`, canonical UTC `recordedAt`, 1–32 finite readings and a 16 KiB packet ceiling. Firmware preserves these semantics. |
| 1. Immutable identity and retries | PASS | UUIDv4 is generated once before enqueue; messageId is persisted in journal metadata; retries read the original serialized bytes. Host tests cover generated UUID shape, identity distinction and persistence. |
| 1. ACK correlation and terminal semantics | PASS | ACK parser validates v2, UUIDv4, outcome, timestamp, optional reason and per-reading rejection enums. The delivery task matches exact messageId. PUBACK remains non-terminal. |
| 2. Delivery state machine | PASS | Explicit persisted, publishing, PUBACK-wait, Backend-ACK-wait, retry, completed, dropped and expired states; host transition and recovery tests pass. |
| 3. Flash journal format | PASS (host) | Two-bank append-only journal, CRCs, event and bank commit markers, messageId metadata, interrupted-tail handling and compaction are implemented and host-tested. ESP-IDF Wear Levelling build passes. |
| 3. DROP diagnostics | PASS (bounded reason) | Firmware durably retains the bounded Backend DROP reason and terminal state. Per-reading `rejected` details and raw ACK JSON are intentionally not persisted; the parser validates them and records the rejected count for diagnostics. |
| 3. Queue capacity | PASS (host) | Admission reserves space for the terminal state event for every pending record. Host tests cover slot-full and byte-full behavior without overwriting existing records. |
| 3. Physical Flash durability | PASS (reboot recovery) | Read-only backup preserved the 0x270000-byte telemetry partition. After the 15-second run, flashing the 60-second image recovered 13 pending and 6 completed records from Flash. No brownout/power-cut test or erase-endurance test was performed. |
| 4. MQTT delivery engine | PASS (physical run) | Root cause was an unconditional commissioning validation publish made with the already-active operational Device credential. Backend correctly denied `/validation`; EMQX `authorization.deny_action=disconnect` closed the session. Firmware now gates validation behind default-off `CONFIG_GREENHOUSE_MQTT_RUN_COMMISSIONING_VALIDATION`. Both physical runs skipped validation, connected over verified TLS, received ACK-topic SUBACK, and showed no subsequent transport EOF or disconnect. |
| 4. MQTT authorization | PASS (physical run) | The existing active Device credential received QoS 1 SUBACK for its exact `/ack` topic and successfully published telemetry to its exact `/telemetry` topic. EMQX showed no post-fix authorization denial. Backend security rules were not changed. A stale local adapter process (PID 42996) held two Redis `gh:ack` entries without an EMQX socket; after SIGTERM it released the pending entries, and the active adapter (PID 79195) continued publishing ACKs. PID 42996 remained alive with only its Redis socket; cleanly stop it from its original development terminal before another adapter is started. |
| 5. Sensor acquisition | PASS (historical synthetic run); BLOCKED (AM2301 follow-up) | Historical automatic task produced 19 consecutive 15-second cycles and 15 consecutive 60-second cycles on the ESP32. The AM2301 driver/decoder passes host tests, but the live GPIO4 capture returned an empty RMT symbol and no physical sample was admitted. |
| 5. Device diagnostics | PASS (physical run) | Serial logs show firmware/build, provider, effective interval, journal capacity/occupancy, Wi-Fi, TLS/MQTT state, each sample's three values and timestamp, message/record IDs, Flash admission, publish/QoS, PUBACK, terminal ACK and journal retirement. |
| 6. Credentials and TLS | PASS (physical run) | Existing Device identity and credential were reused. Both profiles logged TLS with certificate verification, connected to the broker, and reached the local Backend `/livez` endpoint with HTTP 200. Credentials remain local and ignored. |
| 7. Host protocol and journal tests | PASS (existing suite); NOT TESTED (new fault sweep) | Existing suite covers protocol parsing, lifecycle, expiration, recovery, CRC corruption, queue capacity and compaction. This branch adds partial-write injection at all four journal record/state event write stages; the expanded suite must be run before merge. |
| 7. ESP-IDF build and profile selection | PASS (2026-12-25 local build) | ESP-IDF 6.1.1 built and flashed the final physical AM2301 profile for ESP32. The final image is 0xFC1C0 bytes in the 0x180000-byte factory partition, leaving 0x83E40 bytes (34%) free. |
| 8. Physical acceptance | PASS (requested pipeline; 09:12:18 UTC snapshot) | ESP32-D0WD-V3 v3.1 / 4 MiB Flash: 19 samples at 15 seconds and 28 at 60 seconds; 47 batches durably admitted; at least 54 MQTT publishes/PUBACKs (41 captured in monitor logs plus 13 post-monitor Backend deliveries); 47 Backend receipts, 141 accepted measurements, 47 `DONE` terminal ACKs and 47 journal retirements. Redis ACK consumer pending count is zero. The device remains connected with zero in-flight/enqueued/dropped broker messages and no post-fix disconnects. Power-cut, brownout and physical sensor tests remain outside this synthetic pipeline result. |
| 9. Documentation | PASS (software workflow; AM2301 update) | Root README, component guide, commissioning guide, hardware bring-up, storage/delivery architecture, acceptance matrix and physical acceptance runbook document provider selection, the AM2301 two-reading batch and the remaining wiring/pinout acceptance gates. |
| 10. PR and Issue review | PENDING | This reliability follow-up is a separate PR to `main`, based on merged PR #3 and #5. Issue #4 remains open for review and external acceptance gates. |

## Final acceptance gates

| Acceptance dimension | Status |
| --- | --- |
| Protocol v2 design and implementation | PASS |
| Existing host-test coverage | PASS (previous run); expanded fault-boundary coverage NOT TESTED |
| ESP-IDF 6.1.1 physical-provider build | PASS (2026-12-25) |
| Persistent queue implementation | PASS in host tests and physical reboot recovery; brownout/power-cut durability remains untested |
| Hardware identity | PASS for ESP32-D0WD-V3 v3.1 and 4 MiB Flash |
| AM2301 protocol decoder host tests | PASS |
| AM2301 measurement on target ESP32 | BLOCKED (no response pulses observed on provisional GPIO4 mapping) |
| Automatic synthetic telemetry on physical ESP32 | PASS (19 x 15-second; 28 x 60-second cycles) |
| Physical fault/power-loss campaign | NOT TESTED |
| Physical sensor integration | BLOCKED (AM2301 reported on D4; exact board mapping and electrical setup not verified) |
| Ready for controlled Prototype deployment | NO |

The automatic synthetic telemetry pipeline passed on the physical ESP32. The
2026-12-25 follow-up also repaired broker TLS identity, HTTP endpoint selection,
MQTT adapter runtime routing and the Device commissioning lifecycle. A
controlled Prototype using physical environmental measurements remains gated
on a successful AM2301 response, confirmed D4 mapping, calibration, and the
remaining physical power-loss/fault acceptance campaign. The driver has passed
host parser tests and the ESP-IDF 6.1.1 build, but this live hardware attempt
received no valid sensor frame and created no physical AM2301 Backend receipt.
