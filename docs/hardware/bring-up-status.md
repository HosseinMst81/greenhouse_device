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
- Current baseline: `main` at `454f564`; the DS18B20 production integration and
  host coverage are on `feat/ds18b20-production-integration`.
- Host verification: `tests/host/run.sh` passes, including AM2301 pulse-frame,
  checksum and signed-temperature cases, optional DS18B20 mapping and fallback.
- Live integration: Wi-Fi, SNTP recovery, HTTP liveness, verified TLS, MQTT
  commissioning and operational ACK subscription passed. The local MQTT Adapter
  required a process-only broker URL override; its checked-in `.env` was not
  changed.

## Phase status

| Phase | Component | State | Acceptance evidence |
| --- | --- | --- | --- |
| 0 | Repository audit and architecture | IMPLEMENTED | Architecture and safety assessment recorded in this document and the hardware bring-up guide. |
| 1 | AM2301 / DHT21 | INITIAL PHYSICAL TEST PASSED; EXTENDED ACCEPTANCE PENDING | Owner-reported two consecutive physical readings on GPIO4 were valid and traversed the durable journal, MQTT PUBACK, backend terminal `DONE` ACK and committed journal retirement. Extended stability, independent accuracy and production readiness are not established. |
| 2 | DS18B20 | PHYSICAL_TEMPERATURE_READING_CONFIRMED; END_TO_END_TELEMETRY_ACCEPTANCE_PENDING | Reusable RMT-backed 1-Wire/DS18B20 component, standalone serial test app and optional production sampling adapter share the same driver. The owner confirmed substrate-temperature readings with DATA connected to board pin D18 (ESP32 GPIO18); the local `sdkconfig` selects GPIO18. The checked-in Kconfig default remains GPIO32. Production sampling maps exactly one valid probe to `temp_probe_1` and preserves AM2301 telemetry when the probe is absent or invalid. The Backend registers `temp_probe_1` as a Celsius gauge and the application presents it as Substrate temperature. Durable Backend delivery of a physical probe reading and extended stability acceptance remain open. |
| 3 | Substrate moisture sensor | NOT_STARTED | Exact sensor model and electrical interface required. |
| 4 | ESP32-2432S028 touchscreen board | SOFTWARE_TEST_APP_BUILD_VERIFIED; PHYSICAL_TEST_PENDING | Nikushop product photos identify the ESP32-2432S028 family. Family documentation supports ILI9341 TFT + XPT2046 touch and candidate GPIOs. Isolated ESP-IDF 6.1.1 serial test app builds; 0x30160-byte image fits the existing factory partition and its partition table is byte-identical to production. Delivered-board revision/controller and physical rendering/touch remain unverified. |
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
| AM2301 DATA | GPIO4 (owner-confirmed D4 connection) | GPIO4 is a usable bidirectional GPIO on the classic ESP32 and is not one of its strapping pins. The owner physically connected AM2301 DATA to this pin and supplied two valid readings. The carrier-board model is still not recorded. |
| DS18B20 1-Wire DATA | GPIO18 (owner-confirmed D18 connection) | The owner reports valid substrate-temperature readings with DATA on D18/GPIO18. The current local `sdkconfig` selects GPIO18. The component Kconfig default remains GPIO32 for other board configurations. |
| GPIO output bench | GPIO13 default | The repository default is disabled, but the current ignored local `sdkconfig` enables its bounded five-cycle test. Treat GPIO13 as occupied during that local profile; do not attach an actuator. |
| UART0 | GPIO1 TX / GPIO3 RX | Reserved for programming and serial diagnostics. |
| SPI flash | GPIO6–GPIO11 | Reserved for module flash; do not allocate. |
| ESP32 strapping pins | GPIO0, GPIO2, GPIO5, GPIO12, GPIO15 | Avoid external circuits that can disturb reset-time strap levels. |
| Input-only pins | GPIO34–GPIO39 | Input only; no output or internal pull-up/pull-down support. |

AM2301 should use a 3.3 V supply and a DATA pull-up to 3.3 V (typically
4.7–10 kΩ when the sensor assembly does not already provide one). Never pull
DATA up to 5 V. The sensor and ESP32 require a common ground. Confirm whether
the supplied AM2301 assembly includes a pull-up before adding another one.

### Phase 1 — AM2301 initial physical acceptance record

The hardware owner reported the following physical run after connecting the
actual AM2301 DATA line to ESP32 GPIO4 (board label D4), with the sensor powered
from 3.3 V:

| Cycle | Temperature | Relative humidity | Sensor validation |
| ---: | ---: | ---: | --- |
| 1 | 21.90 °C | 27.30 % RH | VALID |
| 2 | 21.80 °C | 27.50 % RH | VALID |

For both cycles, the owner confirmed successful durable telemetry-journal
persist, MQTT PUBACK, backend terminal ACK `DONE`, and committed journal
retirement. This is accepted as an **initial physical integration pass** for
AM2301 acquisition and delivery. It does not establish long-duration stability,
calibrated measurement accuracy, environmental range, or production readiness.
GPIO4 remains reserved for AM2301 DATA.

### Phase 2 — DS18B20 substrate-temperature preparation

The focused wiring, implementation, build, app-only flash/restore and acceptance
runbook is [DS18B20 substrate-temperature bring-up](ds18b20-substrate-temperature.md).

The reusable `greenhouse_ds18b20` component wraps Espressif's maintained
`onewire_bus` RMT backend and `ds18b20` device driver. It enumerates 64-bit ROM
addresses (with ROM CRC validation), limits discovery to eight devices, waits
for the 12-bit conversion interval, and reads scratchpads with CRC validation.
The driver reports missing devices, communication errors, invalid CRC,
uninitialized power-on readings, non-finite values and out-of-range values as
errors. The independent serial test app under
`examples/hardware/ds18b20_test/` uses that same component and does not
initialize or use Wi-Fi, MQTT, backend or telemetry-journal services.
The standalone test application built successfully on 2026-12-25 with
ESP-IDF 6.1.1. Its 175,120-byte (`0x2AC10`) image fits in the existing
`0x180000`-byte factory app partition. The test project's generated partition
table was compared byte-for-byte with the production build and is identical.
This verifies build/layout compatibility, not physical sensor operation.
The production physical provider is now also integrated: AM2301 remains on
GPIO4, and exactly one valid DS18B20 on the configured GPIO is added to the same
telemetry batch as `temp_probe_1`. On the owner's device, DATA is connected to
board pin D18 / ESP32 GPIO18 and the local `sdkconfig` selects GPIO18. The
component's checked-in default remains GPIO32. Missing, invalid or ambiguous probe results are
omitted without blocking the required AM2301 readings. The Backend metric
registry already accepts `temp_probe_1` as Celsius (-55..125 °C), and the
application labels it as Substrate temperature in the environmental overview
and historical charts.

The DS18B20 wiring is three-wire powered mode: VDD to 3V3, GND to common GND,
and DQ/DATA to the configured GPIO18 (board label D18) on the owner's device,
with a 4.7 kΩ pull-up from DQ to 3V3. GPIO32 remains the component default and
must be checked against the selected carrier board before use on another unit.
GPIO4 remains assigned to AM2301. For the owner's three-wire probe, Red is
connected to 3V3, Black to GND and Yellow/DATA to D18/GPIO18. Confirm wire
colors against the actual probe markings or datasheet. The external resistor
must connect between DATA and 3V3. Never pull DATA to 5 V.

## Flash and persistent-data safety

The current 4 MiB partition map is NVS at `0x9000`/`0x6000`, PHY init at
`0xF000`/`0x1000`, factory app at `0x10000`/`0x180000`, and the telemetry data
partition at `0x190000`/`0x270000`. The ranges are contiguous and end at
`0x400000`. The DS18B20 component and isolated test application require no
partition, NVS, bootloader or telemetry-journal changes. Do not change the
partition table or erase Flash as part of sensor bring-up; either action could
destroy pending telemetry or device configuration.

## Phase 1 remaining extended validation

The initial two-cycle physical test is accepted. Before claiming extended
stability or production readiness, capture at least 10 consecutive valid
physical frames across multiple sampling intervals and record the environment,
power/wiring arrangement and any sensor/module pull-up. Compare the sensor
against an independent reference thermometer and hygrometer to assess accuracy.
These are follow-up quality gates, not blockers to beginning DS18B20 software
preparation.

For AM2301, the owner-reported two-cycle run now meets the initial physical
integration gate. A longer stability run and independent accuracy check remain
open. For DS18B20, the owner has confirmed physical temperature readings on
D18/GPIO18. The production provider and telemetry integration are implemented
and host tested. Capture the physical serial log and a Backend record containing
`temp_probe_1`, its terminal `DONE` ACK and journal retirement before marking
end-to-end hardware acceptance. Extended stability and independent accuracy
checks remain open. Do not proceed to Phase 3 until the owner accepts the
DS18B20 hardware test.

### Phase 4 — ESP32-2432S028 touchscreen test application

The selected Nikushop product is the integrated **ESP32-2432S028** development
board, not a passive TFT module for the existing greenhouse ESP32. The product
photos show the `ESP32-2432S028` PCB silkscreen, an ESP32 module, CH340C USB
serial bridge, microSD socket and integrated resistive touchscreen. The vendor
listing describes a 2.8-inch 240 × 320 display. This is product-listing and
photograph evidence, not inspection of the delivered unit.

The matching family V0.1 schematic identifies an XPT2046 resistive-touch IC
and the following **candidate** connections: touch SCLK GPIO25, CS GPIO33,
MOSI GPIO32, MISO GPIO39 and IRQ GPIO36; TFT SCLK GPIO14, MOSI GPIO13,
MISO GPIO12, CS GPIO15, D/C GPIO2, reset tied to the ESP32 EN/reset net, and
backlight enable GPIO21. ESP3D's board-family documentation identifies the
original 2432S028R TFT as ILI9341. The retailer's `ESP32-2432S028` marking lacks
the `R` suffix, so the fitted controller is a strong family match but remains
provisional pending inspection of the delivered unit. XPT2046 is identified
by the matching family schematic and board references, also subject to physical
confirmation.

The family schematic shows a 25Q32 SPI flash IC (32 Mbit = 4 MiB), while the
retailer listing claims 32 MB. Treat the retailer capacity claim as unverified
and do not change this repository's 4 MiB partition layout or flash settings
based on that listing. The schematic also shows separate 3.3 V ESP32 and TFT
regulators, a 5 V input path, microSD SPI, RGB LED, photoresistor and audio
amplifier. These peripherals occupy GPIOs and affect available pins.

This board contains its own ESP32. The intended production topology remains
undecided: standalone HMI/controller replacement versus a second HMI processor
linked to the existing greenhouse ESP32. The test app is intentionally a
standalone bring-up image and does not decide that product architecture. The
family schematic routes the 4-pin power/serial connector's TX/RX to UART0; do
not use it as an independent free UART or connect it to the existing controller
until connector orientation, logic levels, UART routing and power are verified.

An isolated test project now exists at
`examples/hardware/esp32_2432s028_test/`. It uses Espressif `esp_lcd` with
`espressif/esp_lcd_ili9341` 2.1.0 and `atanisoft/esp_lcd_touch_xpt2046` 1.0.6.
It renders red/green/blue/white/black fields, geometry and text, then polls
XPT2046 and logs averaged raw 12-bit coordinates over UART0. It does not start
Wi-Fi, MQTT, telemetry, backend or production application services. The
standalone build passed on ESP-IDF 6.1.1; image size is `0x30160` bytes
(87% of the existing `0x180000` factory partition remains free). Its generated
partition table is byte-identical to the production build. This is compile and
layout evidence only; no board has been flashed or physically tested.

The test app deliberately uses a 4 MiB flash configuration matching the
repository partition map and ignores generated build/sdkconfig/managed
components. Do not flash until the delivered PCB/controller and actual flash
capacity are confirmed. No production source, production sdkconfig, partition
table, NVS or telemetry journal was modified.

**Physical acceptance blockers:**

- Photograph the delivered board front and back, including PCB revision and
  markings on the TFT/controller IC if accessible.
- Confirm the ILI9341 panel and XPT2046 touch controller, or revise the board
  profile/driver if the shipped unit differs.
- Confirm actual flash package marking/capacity; do not rely on the seller's
  32 MB claim.
- Confirm the intended one-controller or two-controller production topology.
- Confirm connector pin order, 5 V supply capability, current budget and 3.3 V
  logic before wiring or flashing.
Reference material reviewed: the [Nikushop selected product listing](https://nikushop.com/product/%d9%86%d9%85%d8%a7%db%8c%d8%b4%da%af%d8%b1-2-8-%d9%84%d9%85%d8%b3%db%8c-%d8%a8%d8%b1-%d9%be%d8%a7%db%8c%d9%87-esp32/), [ESP32-2432S028 family V0.1 schematic](https://www.ardboard.com/downloads/ESP32_2432S028R_Schematics.pdf), and [ESP3D board notes](https://www.esp3d.io/esp3d-tft/version_1x/hardware/esp32/sunton-28-2432/). The schematic supports the touch and GPIO candidate mapping; ESP3D notes identify ILI9341 on the original 2432S028R family. Neither replaces inspection of the delivered unit.
