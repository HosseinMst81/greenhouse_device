# Hardware and bench bring-up

This guide records what the firmware repository confirms about the device and
how to bring up a board safely. It does not replace the manufacturer's ESP32
module or development-board schematic.

## Confirmed hardware facts

| Item | Repository evidence | Integration instruction |
| --- | --- | --- |
| MCU family | ESP-IDF target is `esp32` | Use an ESP32 target supported by the selected ESP-IDF 6.1.1 toolchain. |
| Flash | Defaults select 4 MiB flash | Confirm the fitted module actually has at least 4 MiB. |
| Flash layout | `partitions.csv` defines NVS, PHY init, factory app and `telemetry` data partitions | Preserve the checked-in offsets and sizes unless deliberately migrating stored data. |
| Network | Wi-Fi station configuration | Provide a reachable 2.4 GHz access point. |
| Debug/programming | ESP-IDF serial flash and monitor workflow | Identify the board's USB/UART port from its documentation and the host OS. |
| Sensors | No sensor driver, bus initialization or GPIO assignment is present | Sensor wiring and pin mapping are still an open hardware integration task. |

## Read-only device probe

The connected serial device was queried on 2026-12-12 without writing Flash.
The probe identified an `ESP32-D0WD-V3`, silicon revision `v3.1`, 40 MHz crystal
and 4 MiB Flash. The serial adapter enumerated as `/dev/cu.usbserial-10`. This
confirms the silicon and Flash capacity used by the partition table; it does not
identify the carrier-board vendor/model or any attached sensors. No sensor
measurements or wiring were observed.

The repository does not currently identify a specific DevKit, ESP32 module
revision, regulator, power budget, antenna, connector, or enclosure. It also
contains no electrical schematic, PCB layout, BOM, sensor model, or pinout.
Confirm those items with the hardware owner before connecting external
circuitry. Do not connect a sensor to a guessed GPIO or assume that a pin is
5-V tolerant.

## Flash map

The checked-in 4 MiB layout is:

| Partition | Type | Offset | Size | Purpose |
| --- | --- | ---: | ---: | --- |
| `nvs` | data / nvs | `0x9000` | `0x6000` (24 KiB) | ESP-IDF non-volatile settings |
| `phy_init` | data / phy | `0xF000` | `0x1000` (4 KiB) | RF calibration data |
| `factory` | app / factory | `0x10000` | `0x180000` (1.5 MiB) | Firmware image |
| `telemetry` | data / custom subtype `0x40` | `0x190000` | `0x270000` (2.4375 MiB) | Wear-levelled append-only telemetry journal |

The telemetry queue uses ESP-IDF Wear Levelling over the `telemetry` partition.
Its journal maintains two banks for recovery and compaction. The application
supports at most 300 record slots and 16 KiB per packet; usable backlog also
depends on journal metadata and live records. At the 60-second default, the
300-slot limit provides five hours for the current three-reading packet. See
[`telemetry-delivery-reliability.md`](telemetry-delivery-reliability.md).

**Flash erasure loses local telemetry.** Avoid `idf.py erase-flash` on a device
whose queued data matters. A partition-table migration must be treated as a
storage migration and tested against the records that need to be retained.

## Bench setup

You need:

- The confirmed ESP32 board and its vendor-approved power supply.
- A USB data cable compatible with the board's programming interface.
- A host with ESP-IDF 6.1.1 installed and the ESP-IDF environment activated.
- A 2.4 GHz Wi-Fi network with internet or routed access to the configured
  broker and SNTP server.
- A provisioned Device UUID, Device API key and target MQTT endpoint from the
  Backend environment owner.
- A known serial port for the board.

Before powering the board, inspect it for shorts or damage and confirm the input
voltage and current requirements from the board vendor. Keep external sensors
and actuators disconnected until their voltage levels, power needs and pin
assignments are documented.

## First build and flash

From the repository root:

```bash
source "$HOME/.espressif/tools/activate_idf_v6.1.1.sh"
idf.py --version
idf.py set-target esp32
idf.py menuconfig
idf.py build
tests/host/run.sh
```

Configure Wi-Fi, Device identity, broker, TLS trust and SNTP in `menuconfig`.
The detailed setting names and credential rules are in
[`commissioning.md`](commissioning.md).

Discover the serial device on macOS:

```bash
ls /dev/cu.*
```

Then flash and open the serial monitor:

```bash
idf.py -p /dev/cu.usbserial-XXXX flash monitor
```

Use the actual port reported by the operating system. If the board does not
enter its bootloader automatically, follow the board vendor's BOOT/RESET button
procedure. That procedure varies by board and is intentionally not guessed
here.

## Expected startup behavior

The firmware startup sequence in `main/main.c` is:

1. Validate the locally configured Device UUID, API key and broker endpoint.
2. Mount the telemetry partition and recover committed queue records.
3. Initialize and start the Wi-Fi station, scan, connect and wait up to 30
   seconds for an IP address.
4. Attempt SNTP synchronization. Existing queued records can still be retried
   when time synchronization is unavailable; no simulated packet is created.
5. When Wi-Fi and time are available, issue the HTTP `GET /livez` diagnostic.
6. Start MQTT. If connected and time is valid, publish the commissioning
   validation message and wait for the expected validation-session disconnect
   and bounded reconnect.
7. Start the telemetry delivery task. It reconnects as needed, subscribes to
   the ACK topic and processes persisted records.
8. Keep the queue idle until real sensor acquisition is available. The
   simulated demo helper is opt-in and must be used only in an isolated test
   environment.

Useful log tags include `GREENHOUSE_MAIN`, `GREENHOUSE_WIFI`, `GREENHOUSE_TIME`,
`GREENHOUSE_HTTP`, `GREENHOUSE_MQTT`, `GREENHOUSE_VALIDATION`,
`GREENHOUSE_TELEMETRY`, and `GREENHOUSE_TELEMETRY_QUEUE`.

## Hardware acceptance record

Complete this record for each board revision used for development or release:

| Field | Record |
| --- | --- |
| Board vendor / model | To be confirmed |
| ESP32 module / silicon revision | To be confirmed |
| Board revision | To be confirmed |
| Flash size and manufacturer | Confirm 4 MiB minimum |
| Power supply model and rating | To be confirmed from board requirements |
| USB/UART bridge and serial port | Record observed device path |
| Sensor models and supply voltage | Not integrated in current firmware |
| Sensor bus and GPIO pin map | Not defined in current repository |
| Firmware commit and ESP-IDF version | Record for each test |
| Wi-Fi / TLS / broker test result | Record pass/fail and relevant non-secret logs |
| Reboot and interrupted-write recovery | Test with queued records and verify no committed pending record is lost |

Do not mark hardware acceptance complete based on a successful host test or
firmware compilation. The target board must be exercised with the actual
partition layout, network, broker credentials and power conditions.
