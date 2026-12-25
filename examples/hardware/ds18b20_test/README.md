# DS18B20 standalone hardware test

This ESP-IDF application is intentionally independent of the greenhouse
production runtime. It uses the reusable `greenhouse_ds18b20` component and
only writes sensor ROM addresses, temperature
readings and driver errors to the serial log. It does not initialize Wi-Fi,
MQTT, backend services, NVS or the durable telemetry journal.

## Wiring

| DS18B20 | ESP32 classic |
| --- | --- |
| Red wire (VDD) | 3V3 |
| Black wire (GND) | GND |
| Yellow wire (DQ / DATA) | GPIO32 |
| External resistor | 4.7 kΩ between DQ and 3V3; one terminal on each node |

GPIO32 is a firmware-audited candidate, not a verified connector location on
an unidentified carrier board. Confirm it is exposed and unused before
connecting the sensor. Keep GPIO4 reserved for AM2301 and GPIO13 reserved for
the local GPIO output bench configuration. Confirm the sensor's actual pinout
from its markings or datasheet. The owner currently does not have the 4.7 kΩ
resistor, so physical testing is `BLOCKED_PENDING_PULLUP_RESISTOR`. Do not power
the sensor for a physical test until that resistor is installed. Never pull DQ
up to 5 V.

## Build

Activate ESP-IDF 6.1.1, then run:

```bash
idf.py set-target esp32
idf.py build
```

The app uses the repository's existing 4 MiB `partitions.csv` layout, with the
factory application at `0x10000`. The owner must obtain and install the
required 4.7 kΩ pull-up and confirm GPIO32 exposure before flashing and starting
the physical test. Until then, build only; do not connect or power the sensor.
When the hardware is ready, write only the application image:

```bash
python -m esptool --chip esp32 --port /dev/cu.usbserial-XXXX --baud 460800 \
  write-flash 0x10000 build/ds18b20_hardware_test.bin
idf.py -p /dev/cu.usbserial-XXXX monitor
```

Do not run `idf.py erase-flash`, `erase_region`, or a full-flash operation. The
app-only write does not touch the bootloader, partition table, NVS, PHY init or
telemetry partition. To restore the production application, return to the
repository root, build it, then write only its application image:

```bash
cd ../../..
idf.py build
python -m esptool --chip esp32 --port /dev/cu.usbserial-XXXX --baud 460800 \
  write-flash 0x10000 build/greenhouse_device.bin
```

## Expected serial evidence

- `DS18B20 1-Wire bus initialized on GPIO32`.
- One `Discovered DS18B20` line per detected ROM address.
- Repeated `substrate_temperature=... C status=VALID` lines for a working
  sensor, or explicit per-device/bus errors when a sensor is absent or invalid.

The firmware build is only `BUILD_VERIFIED`. The owner must capture stable
physical readings and review the wiring and serial log before marking
`HARDWARE_TEST_PASSED` or starting the next hardware phase.

See [`docs/hardware/ds18b20-substrate-temperature.md`](../../../docs/hardware/ds18b20-substrate-temperature.md)
for the complete hardware bring-up and acceptance guide.
