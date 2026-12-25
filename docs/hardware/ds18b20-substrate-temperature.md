# DS18B20 Substrate-Temperature Bring-up

**Phase:** DS18B20 substrate-temperature sensing  
**Firmware target:** Classic ESP32 (`CONFIG_IDF_TARGET=esp32`)  
**Framework:** ESP-IDF 6.1.1  
**Status:** `BUILD_VERIFIED` · `BLOCKED_PENDING_PULLUP_RESISTOR`

This document is the focused implementation, wiring, test and acceptance guide
for the DS18B20 phase. It does not authorize a physical test until the external
pull-up resistor is installed and GPIO32 has been confirmed on the actual
carrier board. A successful build is not hardware acceptance.

## 1. Scope and boundaries

The phase adds a reusable DS18B20 1-Wire driver and an isolated serial test
application. The test application discovers supported sensors, prints their
64-bit ROM addresses, requests temperature conversions and reports each
reading or its error every five seconds.

The driver is deliberately separate from sampling, telemetry, persistence,
networking and backend concerns. The standalone test does **not** start Wi-Fi,
MQTT, HTTP, backend communication, NVS access or the durable telemetry
journal. No production sensor-provider integration is claimed by this phase.

The following remain out of scope:

- Substrate-moisture sensing (do not start before DS18B20 acceptance).
- Changes to the AM2301 implementation or its GPIO4 assignment.
- Changes to the production partition table, bootloader, NVS or telemetry data.
- Any actuator, relay or control behavior.

## 2. GPIO selection and pin ownership

| Function | ESP32 GPIO | Decision |
| --- | ---: | --- |
| AM2301 DATA | GPIO4 | Existing owner-tested assignment; keep reserved. |
| DS18B20 DATA | GPIO32 | Firmware-audited candidate selected for this phase. |
| GPIO output bench | GPIO13 | Reserved by the local bench profile. |
| UART0 | GPIO1 / GPIO3 | Keep available for programming and serial logs. |
| SPI flash | GPIO6–GPIO11 | Reserved by the module; never allocate. |
| Strapping pins | GPIO0, GPIO2, GPIO5, GPIO12, GPIO15 | Avoid circuits that can alter reset-time levels. |

GPIO32 is bidirectional and output-capable on the classic ESP32 and is not one
of the listed strapping, UART0 or SPI-flash pins. This is a firmware-level
assessment only: the exact carrier-board model and connector pinout are not
recorded. Before wiring, confirm that the board exposes GPIO32 and that no
on-board peripheral or external circuit already uses it. Do not infer connector
labels from the ESP32 chip family.

The component rejects known-reserved pins including GPIO4 and GPIO13. Its
GPIO32 default can be changed in the standalone test project's Kconfig, but do
not choose another pin without repeating the board and firmware ownership
audit.

## 3. Electrical wiring — mandatory pull-up

Use a three-wire DS18B20 probe powered from 3.3 V:

| Probe signal | Connect to |
| --- | --- |
| VDD (commonly red) | ESP32 3V3 |
| GND (commonly black) | ESP32 GND |
| DQ / DATA (commonly yellow) | ESP32 GPIO32 |
| External pull-up | **4.7 kΩ between DQ/DATA and 3V3** |

Wire colors are conventions, not proof. Confirm the actual probe pinout from
its markings or datasheet before connecting it. Connect all grounds together.
Never pull the 1-Wire data line up to 5 V.

**Safety gate: Do not power or test without the external resistor.**

The internal ESP32 pull-up enabled by the driver is only an assist. It is not a
replacement for the required external 4.7 kΩ resistor. The resistor is currently
unavailable, so physical testing remains blocked. Do not connect/power the probe
for this test until the resistor is installed and GPIO32 exposure is confirmed.

## 4. Firmware implementation

### Reusable component

`components/greenhouse_ds18b20/` wraps Espressif's managed components:

- `espressif/ds18b20` 0.4.0
- `espressif/onewire_bus` 1.1.2 (RMT backend)

The public API is in `include/greenhouse_ds18b20.h`:

- `greenhouse_ds18b20_init()` creates the RMT-backed bus on a validated GPIO.
- `greenhouse_ds18b20_discover()` performs ROM discovery and retains up to
eight DS18B20-family devices (family code `0x28`).
- `greenhouse_ds18b20_read_all()` rediscovers devices, starts a shared
  temperature conversion and reads each device's scratchpad.
- `greenhouse_ds18b20_deinit()` releases sensor handles, bus resources and the
  wrapper context.

Bus operations are serialized. The per-reading `status` must be checked before
using `temperature_c`; a successful overall call means the bus transaction ran,
not that every sensor reading is valid. The implementation relies on the
upstream driver for scratchpad CRC checking and rejects the uninitialized 85 °C
power-on value, non-finite values and readings outside the DS18B20 range
(-55 °C to 125 °C). ROM addresses and individual errors are logged/reported.

### Standalone test application

`examples/hardware/ds18b20_test/` uses the same reusable component. It logs
sensor discovery and then prints each sensor's ROM address, temperature in
Celsius and validity/error status every five seconds. It has no dependency on
the production telemetry pipeline.

## 5. Build

On the development Mac, activate the pinned ESP-IDF environment and build the
standalone app:

```bash
source "$HOME/.espressif/tools/activate_idf_v6.1.1.sh"
cd examples/hardware/ds18b20_test
idf.py set-target esp32
idf.py build
```

The app uses the repository's existing `partitions.csv` layout. The factory
application starts at `0x10000` and has a size of `0x180000` (1.5 MiB). The
recorded test image is 175,120 bytes (`0x2AC10`), which fits that application
slot. The test project's generated partition table was compared byte-for-byte
with the production partition table and was identical.

Build verification proves compilation/linking and image fit only. It does not
prove GPIO32 is physically routed, that the wiring is correct, or that a sensor
is present or accurate.

## 6. Safe app-only flash and serial test

Proceed only after both prerequisites are met:

1. Install the external 4.7 kΩ resistor from DATA to 3V3 and verify the wiring.
2. Confirm GPIO32 is exposed and unused on the exact carrier board.

Then, with the correct serial port substituted, write **only** the application
image at `0x10000`:

```bash
python -m esptool --chip esp32 \
  --port /dev/cu.usbserial-XXXX \
  --baud 460800 \
  write-flash 0x10000 build/ds18b20_hardware_test.bin

idf.py -p /dev/cu.usbserial-XXXX monitor
```

Do not use `idf.py erase-flash`, `erase_region`, a full-flash write, or any
partition/bootloader update for this phase. The app-only write is intended to
leave these existing regions untouched:

| Region | Address / partition | Treatment |
| --- | --- | --- |
| Bootloader | `0x1000` | Do not write. |
| Partition table | `0x8000` | Do not write. |
| NVS | `0x9000` | Preserve. |
| PHY init | `0xF000` | Preserve. |
| Factory application | `0x10000` | Replace only for this test. |
| Telemetry data | `0x190000` (`telemetry`) | Preserve; never erase or overwrite. |

### Restore production application

After the standalone test, return to the repository root, build the normal
production application with the production configuration, then write only its
application image at the same factory offset:

```bash
cd ../../..
# From the repository root, with the production sdkconfig/configuration active:
idf.py build
python -m esptool --chip esp32 \
  --port /dev/cu.usbserial-XXXX \
  --baud 460800 \
  write-flash 0x10000 build/greenhouse_device.bin
```

Do not erase NVS or the telemetry partition during restore. Confirm the
production configuration and build output before flashing; do not reuse the
standalone test image by mistake.

## 7. Expected serial evidence

A successful physical test should include:

1. `DS18B20 1-Wire bus initialized on GPIO32`.
2. At least one `Discovered DS18B20` message with a stable 64-bit ROM address.
3. Repeated valid `substrate_temperature=... C status=VALID` readings.
4. No recurring CRC, bus, disconnect or invalid-reading errors during the
   agreed observation period.

If no sensor is found, stop and check probe pinout, 3V3, common ground, DATA
routing, resistor placement/value and GPIO32 exposure. Do not compensate for a
missing external resistor by relying on the internal pull-up or by changing to
5 V.

## 8. Acceptance record and next gate

Record the following with the physical test evidence:

- Carrier-board vendor/model/revision and the source confirming GPIO32 routing.
- DS18B20 probe model and verified pinout.
- Resistor value and measured/confirmed placement between DATA and 3V3.
- Firmware commit, ESP-IDF version, test image and serial port.
- Serial log containing ROM discovery and repeated readings/errors.
- Observation duration and any resets, disconnects or outliers.

Current phase state:

| Gate | State |
| --- | --- |
| Driver and standalone app implemented | Complete |
| ESP-IDF 6.1.1 standalone build | Verified |
| Partition table compatibility and app slot fit | Verified |
| External 4.7 kΩ pull-up installed | **Pending** |
| GPIO32 carrier-board exposure confirmed | **Pending** |
| Physical serial test | **Not run / blocked** |
| Owner acceptance | **Pending** |
| Substrate-moisture phase | **Do not start until DS18B20 is accepted** |

Only the project owner can accept the physical result and authorize the next
sensor phase. Update `docs/hardware/bring-up-status.md` after acceptance with
the evidence; never promote this phase to `HARDWARE_TEST_PASSED` based on a
build alone.
