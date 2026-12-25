# Hardware Bring-up Status

This document is the status record for the staged hardware bring-up roadmap.
Only the project owner can accept a physical test or authorize final hardware
integration.

## Current baseline

- MCU target: classic ESP32 (`CONFIG_IDF_TARGET="esp32"`). The repository's
  earlier read-only probe recorded ESP32-D0WD-V3 silicon revision 3.1 and 4 MiB
  flash; the exact carrier-board model and pinout are not recorded.
- Framework lock: ESP-IDF 6.1.1 (`dependencies.lock`). The production firmware
  build and host tests passed on 2026-12-25; the image was flashed to the ESP32.
- Git baseline for the 2026-12-25 implementation: `origin/main` at `5b6f129`.
  The implementation is on `feat/am2301-physical-sensor`; it is not yet merged.
- Host verification: `tests/host/run.sh` passes, including AM2301 pulse-frame,
  checksum and signed-temperature cases.
- Live integration: Wi-Fi, SNTP recovery, HTTP liveness, verified TLS, MQTT
  commissioning and operational ACK subscription passed. The local MQTT Adapter
  required a process-only broker URL override; its checked-in `.env` was not
  changed.

## Phase status

| Phase | Component | State | Acceptance evidence |
| --- | --- | --- | --- |
| 0 | Repository audit and architecture | IMPLEMENTED | Architecture and safety assessment recorded in this document and the hardware bring-up guide. |
| 1 | AM2301 / DHT21 | IMPLEMENTED; HARDWARE ACCEPTANCE BLOCKED | RMT driver, 40-bit decoder, checksum validation and two-reading provider are implemented, host-tested, target-built and flashed. The live GPIO4 capture returned no valid response frame. Confirm the exact board D4 mapping and electrical installation before acceptance. |
| 2 | DS18B20 | NOT_STARTED | Wait for Phase 1 owner acceptance. |
| 3 | Substrate moisture sensor | NOT_STARTED | Exact sensor model and electrical interface required. |
| 4 | 2.8-inch touchscreen | NOT_STARTED | Exact board, display controller and touch controller required. |
| 5 | Four-channel relay module | NOT_STARTED | Exact board electrical specifications required. |
| 6 | SIM800C | NOT_STARTED | Power supply and UART/logic-level validation required. |
| 7 | LM2596 | NOT_STARTED | Exact module and measured output requirements required. |

## Architecture proposal

- Put each physical driver in its own ESP-IDF component with a small public
  header and explicit init/read or init/control operations.
- Keep sensor-provider adapters and periodic sampling in
  `greenhouse_sampling`; keep telemetry, networking, persistence and business
  rules outside physical drivers.
- Put independent hardware test projects under `examples/hardware/`. Each
  project should reference the same production driver component through
  `EXTRA_COMPONENT_DIRS`, so test firmware and production firmware compile the
  same driver source.
- Keep protocol decoding and validation host-testable where possible. The
  target test application should report raw driver errors and measured values
  over the serial monitor without requiring Wi-Fi, MQTT or backend services.
- Maintain one pin map here and in the hardware guide. Add a GPIO assignment
  only after checking the exact board pinout and all active component claims.

## GPIO and electrical assessment

| Signal | Current/proposed GPIO | Assessment |
| --- | ---: | --- |
| AM2301 DATA | GPIO4 (provisional mapping for board label D4) | GPIO4 is a usable bidirectional GPIO on the classic ESP32 and is not one of its strapping pins. The mapping from the board's D4 label to GPIO4 remains board-specific and must be confirmed against the exact carrier-board pinout. The live test observed idle-high but no response pulses. |
| GPIO output bench | GPIO13 default, disabled | No current runtime claim while disabled. GPIO13 is a candidate only; check carrier-board wiring before enabling. |
| UART0 | GPIO1 TX / GPIO3 RX | Reserved for programming and serial diagnostics. |
| SPI flash | GPIO6–GPIO11 | Reserved for module flash; do not allocate. |
| ESP32 strapping pins | GPIO0, GPIO2, GPIO5, GPIO12, GPIO15 | Avoid external circuits that can disturb reset-time strap levels. |
| Input-only pins | GPIO34–GPIO39 | Input only; no output or internal pull-up/pull-down support. |

AM2301 should use a 3.3 V supply and a DATA pull-up to 3.3 V (typically
4.7–10 kΩ when the sensor assembly does not already provide one). Never pull
DATA up to 5 V. The sensor and ESP32 require a common ground. Confirm whether
the supplied AM2301 assembly includes a pull-up before adding another one.

## Flash and persistent-data safety

The current 4 MiB partition map is NVS at `0x9000`/`0x6000`, PHY init at
`0xF000`/`0x1000`, factory app at `0x10000`/`0x180000`, and the telemetry data
partition at `0x190000`/`0x270000`. The ranges are contiguous and end at
`0x400000`. The AM2301 driver proposal requires no partition, NVS, bootloader or
telemetry-journal changes. Do not change the partition table or erase Flash as
part of sensor bring-up; either action could destroy pending telemetry or
device configuration.

## Phase 1 entry checklist

Before AM2301 implementation is accepted for production hardware use:

1. Confirm the exact ESP32 carrier-board model and that its D4 pin is GPIO4.
2. Confirm the sensor's supply voltage and whether its assembly has a DATA
   pull-up.
3. Recheck DATA, VCC, common GND and the external pull-up (4.7–10 kΩ to 3.3 V
   if the sensor assembly does not include one). Never pull DATA up to 5 V.
4. Capture at least 10 consecutive valid sensor frames on the target board.
   Record repeated temperature/humidity readings before marking
   `HARDWARE_TEST_PASSED` or proceeding to Phase 2.

The 2026-12-25 live run did not meet this acceptance gate: the RMT receiver
returned a single zero-duration symbol. No physical measurement was admitted to
the telemetry journal or sent to the Backend. The firmware deliberately fails
closed on this condition.
