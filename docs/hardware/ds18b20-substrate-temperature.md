# DS18B20 Substrate-Temperature Bring-up

**Phase:** DS18B20 substrate-temperature sensing and production telemetry integration
**Firmware target:** Classic ESP32 (`CONFIG_IDF_TARGET=esp32`)
**Framework:** ESP-IDF 6.1.1
**Status:** `PRODUCTION_SOFTWARE_INTEGRATED_BUILD_VERIFIED` · `PHYSICAL_TEMPERATURE_READING_CONFIRMED_ON_D18_GPIO18` · `END_TO_END_TELEMETRY_ACCEPTANCE_PENDING`

This document is the focused implementation, wiring, test and acceptance guide
for the DS18B20 phase. The owner has confirmed physical substrate-temperature
readings with DATA connected to board pin D18 (ESP32 GPIO18). Durable Backend
delivery and extended stability acceptance remain pending.

## 1. Scope and boundaries

The phase adds a reusable DS18B20 1-Wire driver, an isolated serial test
application, and an optional production sampling adapter. The test application
discovers supported sensors, prints their 64-bit ROM addresses, requests
temperature conversions and reports each reading or its error every five
seconds. The production physical provider samples AM2301 on GPIO4 and, when one
valid DS18B20 is present on the configured GPIO, adds `temp_probe_1` to the same
durable telemetry batch.

The low-level driver remains separate from sampling, telemetry, persistence,
networking and backend concerns. The sampling adapter owns optional integration
and maps exactly one discovered probe to `temp_probe_1`. If the probe is absent,
ambiguous (more than one device), or returns an invalid reading, the adapter
omits that metric and preserves valid AM2301 temperature/humidity telemetry.
The standalone test does **not** start Wi-Fi, MQTT, HTTP, backend communication,
NVS access or the durable telemetry journal.

The following remain out of scope:

- Substrate-moisture sensing (do not start before DS18B20 acceptance).
- Changes to the AM2301 implementation or its GPIO4 assignment.
- Changes to the production partition table, bootloader, NVS or telemetry data.
- Any actuator, relay or control behavior.

## 2. GPIO selection and pin ownership

| Function | ESP32 GPIO | Decision |
| --- | ---: | --- |
| AM2301 DATA | GPIO4 | Existing owner-tested assignment; keep reserved. |
| DS18B20 DATA | GPIO18 (board label D18) | Owner-confirmed physical connection; local `sdkconfig` selects GPIO18. |
| GPIO output bench | GPIO13 | Reserved by the local bench profile. |
| UART0 | GPIO1 / GPIO3 | Keep available for programming and serial logs. |
| SPI flash | GPIO6–GPIO11 | Reserved by the module; never allocate. |
| Strapping pins | GPIO0, GPIO2, GPIO5, GPIO12, GPIO15 | Avoid circuits that can alter reset-time levels. |

GPIO18 is a general-purpose bidirectional GPIO on the classic ESP32. The owner
has connected the probe to board pin D18 and confirmed temperature readings.
The exact carrier-board model and complete connector pinout are still not
recorded; retain the board-specific D18/GPIO18 mapping in the local configuration.

The component rejects known-reserved pins including GPIO4 and GPIO13. Its
`CONFIG_GREENHOUSE_DS18B20_DATA_GPIO` Kconfig default is GPIO32 and is shared by
the production adapter and standalone test app. This device's ignored local
`sdkconfig` overrides it with GPIO18 (`CONFIG_GREENHOUSE_DS18B20_DATA_GPIO=18`).
Do not copy that override to another board without checking its pinout.

The production `greenhouse_sampling` component now depends on this driver.
When `CONFIG_GREENHOUSE_SENSOR_PROVIDER_PHYSICAL` is selected, startup initializes
AM2301 first and then attempts to initialize the optional DS18B20 bus using
`CONFIG_GREENHOUSE_DS18B20_DATA_GPIO` (GPIO18 on the owner's device; default GPIO32).
A DS18B20 bus-init or
per-cycle probe failure does not disable AM2301 sampling. Exactly one valid
device maps to `temp_probe_1`; zero or multiple devices are omitted rather than
being assigned an ambiguous metric identity. The batch validator accepts the
optional `temp_probe_1` alongside the required AM2301 metrics and the existing
optional CO₂ metric. The telemetry journal, packet identity, ACK and retirement
logic are unchanged.

The Backend already registers `temp_probe_1` as a Celsius gauge with the broad
DS18B20 physical range (-55 °C to 125 °C). The application presents it as
**Substrate temperature** in the environmental overview and historical probe
channels.

## 3. Electrical wiring — mandatory pull-up

Use a three-wire DS18B20 probe powered from 3.3 V:

| Probe signal | Connect to |
| --- | --- |
| VDD (commonly red) | ESP32 3V3 |
| GND (commonly black) | ESP32 GND |
| DQ / DATA (commonly yellow) | ESP32 GPIO18 (board label D18 on the owner's device) |
| External pull-up | **4.7 kΩ between DQ/DATA and 3V3** |

Wire colors are conventions, not proof. Confirm the actual probe pinout from
its markings or datasheet before connecting it. Connect all grounds together.
Never pull the 1-Wire data line up to 5 V.

The internal ESP32 pull-up enabled by the driver is only an assist. It is not a
replacement for the required external 4.7 kΩ resistor. Use the external pull-up
between DATA and 3V3; never pull DATA up to 5 V.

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

Build verification proves compilation/linking and image fit only. The owner has
separately confirmed a physical DS18B20 temperature reading on D18/GPIO18; this
does not establish calibrated accuracy or long-duration stability.

The production firmware was also built with ESP-IDF 6.1.1 after the provider
integration. The application image is 1,059,888 bytes (`0x102C30`) in the
existing `0x180000`-byte factory slot, leaving 512,976 bytes (33%) free. This
was a build only; no firmware was flashed as part of this change.

## 6. Safe app-only flash and serial test

The owner has already confirmed a working physical temperature reading on D18.
For repeatable acceptance and any new board, verify the following before use:

1. Install the external 4.7 kΩ resistor from DATA to 3V3 and verify the wiring.
2. Confirm the selected GPIO is exposed and unused on the exact carrier board.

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

1. `Optional DS18B20 substrate probe enabled on GPIO18` and
   `DS18B20 1-Wire bus initialized on GPIO18`.
2. At least one `Discovered DS18B20` message with a stable 64-bit ROM address.
3. Repeated `DS18B20 substrate probe ROM=... temperature=...C status=VALID`
   and sampling `substrate_temp=...C` records.
4. A durable telemetry batch containing `temp_probe_1`, followed by the
   matching backend terminal `DONE` acknowledgement and journal retirement.
5. No recurring CRC, bus, disconnect or invalid-reading errors during the
   agreed observation period.

If no sensor is found, stop and check probe pinout, 3V3, common ground, DATA
routing, resistor placement/value and selected GPIO exposure. Do not compensate
for a missing external resistor by relying on the internal pull-up or by changing
to 5 V.

## 8. Acceptance record and next gate

Record the following with the physical test evidence:

- Carrier-board vendor/model/revision and the source confirming D18/GPIO18 routing.
- DS18B20 probe model and verified pinout.
- Resistor value and measured/confirmed placement between DATA and 3V3.
- Firmware commit, ESP-IDF version, test image and serial port.
- Serial log containing ROM discovery and repeated readings/errors.
- Observation duration and any resets, disconnects or outliers.

Current phase state:

| Gate | State |
| --- | --- |
| Driver and standalone app implemented | Complete |
| Production sampling adapter and `temp_probe_1` telemetry integration | Build verified |
| Application substrate-temperature overview, labels and historical channel | 200 frontend tests, ESLint, TypeScript and production build passed |
| ESP-IDF 6.1.1 standalone build | Verified |
| Partition table compatibility and app slot fit | Verified |
| Owner-confirmed physical DS18B20 reading on D18 / GPIO18 | **Confirmed** |
| Local firmware configuration selects GPIO18 | **Confirmed (`sdkconfig`)** |
| Durable telemetry containing `temp_probe_1` reaches Backend and receives terminal `DONE` | **Pending evidence** |
| Extended stability and measurement accuracy acceptance | **Pending** |
| Substrate-moisture phase | **Do not start until DS18B20 is accepted** |

Only the project owner can accept the physical result and authorize the next
sensor phase. Update `docs/hardware/bring-up-status.md` after acceptance with
the evidence; never promote this phase to `HARDWARE_TEST_PASSED` based on a
build alone.
