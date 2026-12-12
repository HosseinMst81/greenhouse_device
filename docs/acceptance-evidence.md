# Firmware mission requirement-to-evidence matrix

Status reflects evidence collected on 2026-12-12. `PASS` means the stated
software evidence exists; it does not imply physical acceptance.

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
| 3. Physical Flash durability | NOT TESTED | Simulated Flash tests do not prove Wear Levelling behavior, brownout handling, actual erase endurance or power-cut recovery on the fitted module. |
| 4. MQTT delivery engine | PARTIAL | Exact device telemetry/ACK topics, QoS 1, SUBACK gating with exact granted QoS, PUBACK separation, one in-flight record, reconnect and bounded retry logic compile. No live broker/Backend session was run. |
| 4. MQTT authorization | NOT TESTED | No live broker ACL test was run. Firmware uses only the device-specific telemetry and ACK topics and adds no wildcard permissions. |
| 5. Sensor acquisition | BLOCKED | No sensor model, interface, power requirements or wiring were available. No sensor driver, periodic sampling task or calibration path is present. Normal startup no longer publishes simulated measurements. |
| 5. Device diagnostics | PARTIAL | Queue depth/free bytes, per-record retry count, terminal outcome, bounded DROP reason and storage errors are logged. A consolidated uptime/oldest-age/last-terminal diagnostics surface and sensor-fault state await the sensor integration. |
| 6. Credentials and TLS | PARTIAL | Device credentials are local `sdkconfig` values and are not tracked. Checked-in defaults enable TLS verification. The current local `sdkconfig` selects development TCP port 1883 with TLS disabled; Backend production examples use TLS on 8883. No production broker certificate/handshake was verified. |
| 7. Host protocol and journal tests | PASS | `tests/host/run.sh`: protocol/lifecycle suite PASS; durable journal/recovery/capacity/compaction suite PASS. Includes runtime SNTP retry policy, untrusted-time gating, expiry-before-MQTT ordering, offline expiration/compaction/reconnect, invalid ACK, messageId mismatch, torn writes, CRC and bounded DROP reason recovery. |
| 7. ESP-IDF build and size | PASS | ESP-IDF 6.1.1 clean build with TLS enabled: binary file 1,067,072 bytes (`0x104840`), with 32% free in the 1.5 MiB factory partition. DRAM static use is 60,023 bytes (33.21%), with 120,713 bytes remaining. The local developer `sdkconfig` separately selects plaintext MQTT for the development listener. |
| 8. Physical acceptance | BLOCKED | Chip/Flash identity was read successfully, but firmware was not flashed and no physical sensor or live Backend acceptance scenarios were run. Use `physical-acceptance-runbook.md`. |
| 9. Documentation | PARTIAL | Root README, component guide, commissioning guide, hardware bring-up, storage/delivery architecture, five Mermaid diagrams and physical acceptance runbook are present. Actual wiring and GPIO tables cannot be completed until the carrier board and sensors are identified. |
| 10. PR and Issue review | PENDING | PR #3 is the existing feature branch review target. Update it and Issue #4 with the final commit and evidence. No merge is authorized or performed. |

## Final acceptance gates

| Acceptance dimension | Status |
| --- | --- |
| Protocol v2 design and implementation | PASS |
| Host-test complete | PASS |
| ESP-IDF firmware build complete | PASS, pending final rerun after last edits |
| Persistent queue implementation | PASS in host simulation; physical Flash durability not tested |
| Hardware identity | PASS for ESP32-D0WD-V3 v3.1 and 4 MiB Flash |
| Sensor hardware integrated | BLOCKED |
| Physical acceptance | NOT TESTED |
| Ready for controlled Prototype deployment | NO |

The firmware can be reviewed and built. Controlled Prototype deployment remains
blocked on identified and wired sensors, a production TLS broker configuration,
and the physical fault/recovery acceptance campaign.
