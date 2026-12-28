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
| Sensors and bench output | AM2301/DHT21 and DS18B20 physical readings are owner-confirmed; relay Channel 1 software support is configured on GPIO16 | AM2301 DATA is GPIO4/D4. The owner's DS18B20 DATA is connected to D18/GPIO18 and the local `sdkconfig` selects GPIO18; component default remains GPIO32. The owner has connected relay IN1 to D16/GPIO16, common GND, and relay VCC to a separate 5 V supply; verify the relay input electrical compatibility before running the test. |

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

## AM2301/DHT21 wiring and configuration

The optional physical provider is implemented for the AM2301/DHT21 single-wire
temperature/humidity sensor. It uses the ESP32 RMT peripheral to capture the
microsecond pulse train and rejects incomplete frames, checksum errors and
out-of-range values before a batch can reach the telemetry journal.

The current local profile selects `GREENHOUSE_SENSOR_PROVIDER_PHYSICAL` and
`GREENHOUSE_AM2301_DATA_GPIO=4`. This maps the board label `D4` to GPIO4, as on
common ESP32 DevKit V1 layouts. The exact carrier-board model is not recorded in
this repository, so confirm its pinout/silkscreen before relying on this mapping.

| AM2301 connection | ESP32 connection | Requirement |
| --- | --- | --- |
| VCC | 3V3 | Use 3.3 V logic; do not pull DATA up to 5 V. |
| GND | GND | Sensor and ESP32 must share ground. |
| DATA | D4 / GPIO4 in the current profile | Open-drain, bidirectional data line. |

Use an external 4.7–10 kΩ pull-up from DATA to 3.3 V when the sensor/module does
not already contain one. The ESP32 internal pull-up is enabled as an assist, not
as a substitute for the external pull-up on a typical cable/breadboard setup.
The firmware default sampling period is 60 seconds, comfortably slower than the
sensor's minimum inter-read interval. The sensor reports temperature and
relative humidity only; this provider deliberately omits `co2_level`. A separate
CO₂ sensor is required before that metric can be reported as measured data.

The hardware owner has confirmed two valid physical readings on GPIO4 with
3.3 V power: 21.90 °C / 27.30 % RH and 21.80 °C / 27.50 % RH. Both readings
were persisted to the durable journal, received MQTT PUBACK and backend terminal
`DONE`, and were retired from the journal. This passes the initial physical
integration test; extended stability and independent accuracy validation remain
open. GPIO4 is reserved for AM2301.

## DS18B20 substrate-temperature sensor

The reusable driver is `components/greenhouse_ds18b20/`; its independent
serial-only test application is `examples/hardware/ds18b20_test/`. It uses
Espressif's RMT-backed `onewire_bus` and DS18B20 device components, enumerates
ROM addresses, validates the sensor scratchpad through the maintained driver,
and prints individual valid/error states. The test application does not start
Wi-Fi, MQTT, telemetry or backend communication.

The owner's current connection uses board pin D18 / ESP32 GPIO18, and the local
`sdkconfig` selects GPIO18. The component Kconfig default remains GPIO32 for
other board configurations. The exact carrier board is not identified in this
repository, so verify the selected GPIO against the board pinout before moving
the sensor to another board. Do not reuse GPIO4 (AM2301) or GPIO13 (the local
GPIO output bench configuration).

Use normal three-wire power, not parasitic mode:

| DS18B20 signal | ESP32 connection | Requirement |
| --- | --- | --- |
| Red wire (VDD) | 3V3 | Use 3.3 V supply and logic. |
| Black wire (GND) | GND | Common ground with ESP32. |
| Yellow wire (DQ / DATA) | D18 / GPIO18 on the owner's device | 1-Wire data line. |
| External pull-up | DQ to 3V3 | Required 4.7 kΩ resistor: one terminal to DATA, the other to 3V3. |

Use the required external 4.7 kΩ pull-up from DATA to 3V3. The owner has
confirmed physical substrate-temperature readings on D18/GPIO18. Confirm the
actual sensor package/module pinout against its markings or datasheet before
applying power to another probe. Never pull DQ up to 5 V. The standalone test repeatedly discovers ROM addresses
and prints temperature or a per-device error every five seconds. A successful
build is `BUILD_VERIFIED`, not `HARDWARE_TEST_PASSED`. For the complete
implementation/API summary, GPIO audit, safe app-only flash/restore procedure
and physical acceptance record, see
[DS18B20 substrate-temperature bring-up](hardware/ds18b20-substrate-temperature.md)
and [current sensor capabilities](hardware/current-sensor-capabilities.md).

### Build and non-erasing hardware test

From the repository root, with ESP-IDF 6.1.1 activated:

```bash
cd examples/hardware/ds18b20_test
idf.py set-target esp32
idf.py build
```

The example uses the checked-in `partitions.csv` geometry so its factory app
image is linked for offset `0x10000`. Confirm the selected GPIO and external
4.7 kΩ pull-up, then flash **only** the application image:

```bash
python -m esptool --chip esp32 --port /dev/cu.usbserial-XXXX --baud 460800 \
  write-flash 0x10000 build/ds18b20_hardware_test.bin
idf.py -p /dev/cu.usbserial-XXXX monitor
```

This command intentionally writes only the factory application image. Do not
run `idf.py erase-flash`, `erase_region`, or a full-flash operation. It does not
rewrite NVS (`0x9000`), PHY init (`0xF000`), or the telemetry journal
(`0x190000`–`0x3FFFFF`). The test image occupies only the factory app region
beginning at `0x10000`; the generated image is 175,120 bytes. The bootloader at
`0x1000`, partition table at `0x8000`, NVS, PHY init and telemetry partition are
left untouched. To restore production, return to the repository root, build
the production project, then write only its application image:

```bash
cd ../../..
idf.py build
python -m esptool --chip esp32 --port /dev/cu.usbserial-XXXX --baud 460800 \
  write-flash 0x10000 build/greenhouse_device.bin
```

The owner must review serial evidence before Phase 2 can be marked
`HARDWARE_TEST_PASSED` or Phase 3 begins.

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

1. Initialize Relay 1 and start its UART command interface, then initialize
   the optional GPIO bench output. In the current local profile, Relay Channel 1
   GPIO control is enabled on GPIO16, initialized OFF, and runs its configured
   bounded click test before any other application peripheral, network or
   telemetry service starts.
2. Validate the locally configured Device UUID, API key and broker endpoint.
3. Mount the telemetry partition and recover committed queue records.
4. Initialize and start the Wi-Fi station, scan, connect and wait up to 30
   seconds for an IP address.
5. Attempt SNTP synchronization. Existing queued records can still be retried
   when time synchronization is unavailable; no simulated packet is created.
6. When Wi-Fi and time are available, issue the HTTP `GET /livez` diagnostic.
7. Start MQTT. If connected and time is valid, publish the commissioning
   validation message and wait for the expected validation-session disconnect
   and bounded reconnect.
8. Start the telemetry delivery task. It reconnects as needed, subscribes to
   the ACK topic and processes persisted records.
9. Keep the queue idle until real sensor acquisition is available. The
   simulated demo helper is opt-in and must be used only in an isolated test
   environment.

Useful log tags include `GREENHOUSE_MAIN`, `GREENHOUSE_WIFI`, `GREENHOUSE_TIME`,
`GREENHOUSE_HTTP`, `GREENHOUSE_MQTT`, `GREENHOUSE_VALIDATION`,
`GREENHOUSE_TELEMETRY`, and `GREENHOUSE_TELEMETRY_QUEUE`.

## Optional GPIO output bench preparation

The classic ESP32 silicon supports GPIO13 as a digital output and GPIO13 is
not one of its boot-strapping pins. The current hardware evidence identifies
the ESP32-D0WD-V3 silicon, but not the carrier-board model, schematic, header
pinout, or existing board circuitry. GPIO13 is therefore only the default
candidate in the disabled configuration; its availability and electrical
suitability on the fitted board remain unverified. Do not enable it until the
carrier-board documentation confirms that the pad is exposed and unused.
GPIO13 is also multiplexed with JTAG MTCK, HSPI MOSI and touch-sensor T4; verify
that the fitted module and any attached debug/peripheral circuitry do not use
those functions before selecting it.

The `greenhouse_gpio_output` component is independent of sampling and
telemetry. It is disabled by default. When enabled, it preloads the inactive
output latch before changing the pad to output mode, then reports the selected
GPIO and polarity. The configuration supports active-high and active-low
circuits. Logical OFF is low for active-high and high for active-low.

Software cannot control the pad while the chip is in reset or before the
application initializes it. The external circuit must therefore hold its
input inactive during reset and boot: use a suitable external pull-down for
active-high OFF or pull-up for active-low OFF, after checking the board and
indicator input requirements. Internal pulls are disabled by this component.
The current ESP-IDF configuration reboots after a fatal system panic, allowing
the external bias to hold the input inactive after reset. Software cannot
guarantee a safe level if execution stalls while actively driving ON; any
future actuator driver would need an independent hardware enable/watchdog path
that defaults disabled.

The following items are still unverified and must be recorded during physical
acceptance before this output can be considered for a relay driver:

- Carrier-board GPIO13 exposure, routing and electrical connectivity.
- GPIO output voltage/current limits against the selected indicator or driver
  input requirements.
- Relay input polarity and the actual transistor/opto-isolated driver circuit.
- External pull-up/pull-down values and behavior during reset and boot.
- Physical inactive level throughout power-up, reset and brownout.
- Physical final OFF level after the bounded test, including a failed GPIO
  write or interrupted test.
- Electrical isolation, relay contact/load wiring and actuator-side safety.

No vendor relay schematic, input-stage specification, driver circuit or
isolation evidence is present in this repository. Do not connect a relay
actuator, mains circuit, or any load whose electrical requirements have not
been reviewed.

## Relay Channel 1 control

The dedicated `greenhouse_relay` component provides logical four-channel
control, with only Channel 1 mapped to the configurable
`CONFIG_GREENHOUSE_RELAY_GPIO` (current local selection: GPIO16 / D16, as
connected by the owner). The owner confirmed active-low triggering by briefly
connecting IN1 to GND, so ON maps to LOW and OFF maps to HIGH. The UART0 command
interface accepts `relay on`, `relay off`, `relay toggle`, `relay status` and
`relay help`. Automatic relay cycling at boot is disabled; the relay initializes
OFF and is operated manually from the serial console. GPIO pad readback is
sampled after a 1 ms settling interval and is reported separately from the
commanded state. Never connect a 5 V signal to an ESP32 GPIO. See
[`relay-1-control.md`](hardware/relay-1-control.md) for the electrical review,
configuration and physical acceptance steps.

To run the local indicator test after confirming the carrier-board pinout and
the low-voltage indicator circuit, open `idf.py menuconfig` and enable
`Greenhouse GPIO Output Bench` → `Enable the local GPIO output`. Confirm the
GPIO number and active polarity, then enable `Run bounded local GPIO indicator
test at startup`. The default test performs five cycles: 500 ms ON and 500 ms
OFF per cycle, then leaves the output logically OFF. The cycle count can be
configured from 1 to 60. Build and flash the local test configuration with
`idf.py build` and `idf.py -p /dev/cu.usbserial-XXXX flash monitor`, replacing
the port with the one currently reported by macOS. Keep the test disabled for
normal firmware operation.

Use only a known low-voltage indicator circuit with an appropriate current
limiting resistor and verified voltage/current compatibility. With power
removed, wire the indicator to the confirmed GPIO and board ground according
to its polarity and circuit specification. Reboot and observe that the
indicator stays inactive before the application starts, blinks for the
configured finite test, and ends inactive. Repeat with a reset during the test
and confirm the external bias keeps the circuit inactive while the ESP32 is
reset. Verify the physical final OFF level after the test with a meter or
suitable logic probe. Record the board model/revision, pinout source, indicator
part number, resistor, polarity, and observed result. Physical LED verification
is pending; no relay hardware or actuator has been electrically validated.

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
| Sensor bus and sensor GPIO pin map | Not defined in current repository |
| Bench output GPIO | GPIO13 candidate; carrier-board availability and electrical suitability pending |
| Firmware commit and ESP-IDF version | Record for each test |
| Wi-Fi / TLS / broker test result | Record pass/fail and relevant non-secret logs |
| Reboot and interrupted-write recovery | Test with queued records and verify no committed pending record is lost |

Do not mark hardware acceptance complete based on a successful host test or
firmware compilation. The target board must be exercised with the actual
partition layout, network, broker credentials and power conditions.

## ESP32-2432S028 2.8-inch touchscreen board

The selected Nikushop product photos identify the PCB family as
`ESP32-2432S028`. It is a complete ESP32 board with an integrated 2.8-inch
resistive TFT, CH340C USB-to-UART bridge and microSD socket; it is not a passive
TFT for the existing greenhouse controller. The vendor listing describes a
240 × 320 panel. Treat these as product-listing/photo facts until the delivered
unit is inspected.

The family V0.1 schematic is a useful **candidate reference**, not proof that
the delivered board has the same PCB revision or TFT module. Its XPT2046 touch
controller uses GPIO25 (SCLK), GPIO33 (CS), GPIO32 (MOSI), GPIO39 (MISO) and
GPIO36 (IRQ). Candidate TFT wiring is GPIO14 (SCLK), GPIO13 (MOSI), GPIO12
(MISO), GPIO15 (CS), GPIO2 (D/C), TFT reset tied to the ESP32 EN/reset net, and
GPIO21 (backlight enable). ESP3D documents the original 2432S028R family TFT
as ILI9341; the retailer marking is `ESP32-2432S028` without the `R` suffix,
so ILI9341 is a strong family match but still provisional until the delivered
unit is inspected.

The family schematic also allocates GPIOs to the microSD interface (GPIO5,
GPIO18, GPIO19, GPIO23), RGB LED (GPIO4, GPIO16, GPIO17), photoresistor
(GPIO34), audio amplifier (GPIO26), and exposed connector signals (GPIO21,
GPIO22, GPIO35, GPIO27). GPIO35 is input-only. These are not spare pins simply
because they are exposed on a header. In particular, the existing greenhouse
firmware's AM2301 GPIO4 and candidate DS18B20 GPIO32 assignments belong to the
other ESP32 board; they must not be transferred to this board without a
board-specific resource plan. The touchscreen itself already consumes GPIO32.

The family schematic shows a 25Q32 flash device (32 Mbit / 4 MiB), whereas the
retailer listing claims 32 MB. Confirm the fitted flash marking/capacity on the
actual board; do not change the greenhouse project's partition table or
sdkconfig based on the retailer claim. The schematic shows 5 V input and
separate AMS1117-3.3 regulators for the ESP32 and TFT, but actual board power
and current capability must be checked against the shipped revision before
sharing a supply. Use 3.3 V logic only; never connect 5 V signals to ESP32 GPIO.

The family schematic shows a 4-pin power/serial connector labelled VIN, TXD2,
RXD2 and GND. The same schematic routes TXD2/RXD2 through 100-ohm resistors to
ESP32 U0TXD/U0RXD, so treat it as UART0/programming/debug serial rather than an
independent free UART until continuity and the exact board connector are
verified. Do not connect it to the existing greenhouse ESP32 yet.

An isolated test application is implemented at
`examples/hardware/esp32_2432s028_test/`. It uses `esp_lcd` with the ILI9341
panel driver and XPT2046 touch driver, displays five color fields and a geometry
pattern, and reports raw touch ADC coordinates over serial. It is standalone:
no Wi-Fi, MQTT, telemetry or backend is started. The ESP-IDF 6.1.1 build passed;
the 0x30160-byte image fits the existing 0x180000 factory partition and the
test partition table is byte-identical to production. It has not been flashed
or physically tested.

The app uses the family pin candidates only as a provisional board profile.
The TFT uses SPI3 on GPIO14/13/12 with CS15 and D/C2; touch uses SPI2 on
GPIO25/32/39 with CS33 and polling (IRQ not required). The TFT reset is treated
as tied to EN, so the app does not drive an extra reset GPIO. It allocates a
small DMA-capable stripe buffer rather than a full-screen framebuffer.

Do not flash until the delivered panel/controller and actual flash capacity
are confirmed. The app requests the existing 4 MiB flash/partition layout; it
does not modify the production sdkconfig, partition table, NVS or telemetry
journal. No wiring or inter-controller connection has been performed. The
owner still needs to choose whether the board is a standalone replacement
controller or a second HMI node.
References: [Nikushop product listing](https://nikushop.com/product/%d9%86%d9%85%d8%a7%db%8c%d8%b4%da%af%d8%b1-2-8-%d9%84%d9%85%d8%b3%db%8c-%d8%a8%d8%b1-%d9%be%d8%a7%db%8c%d9%87-esp32/), [ESP32-2432S028 family schematic](https://www.ardboard.com/downloads/ESP32_2432S028R_Schematics.pdf), [ESP3D board reference](https://www.esp3d.io/esp3d-tft/version_1x/hardware/esp32/sunton-28-2432/).
