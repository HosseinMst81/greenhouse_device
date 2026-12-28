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
| Yellow wire (DQ / DATA) | GPIO18 on the owner's device; standalone Kconfig default is GPIO32 |
| External resistor | 4.7 kΩ between DQ and 3V3; one terminal on each node |

The production firmware on the owner's device uses board pin D18 / ESP32 GPIO18
and has returned physical substrate-temperature readings. The standalone app
uses the shared `CONFIG_GREENHOUSE_DS18B20_DATA_GPIO` setting, whose checked-in
default is GPIO32; set it to GPIO18 when testing on the same board. Confirm the
selected pin is exposed and unused on any other carrier board. Keep GPIO4
reserved for AM2301 and GPIO13 reserved for the local GPIO output bench
configuration. Confirm the sensor's actual pinout from its markings or
datasheet. Use the required 4.7 kΩ DATA-to-3V3 pull-up and never pull DQ up to
5 V.

## Build

Activate ESP-IDF 6.1.1, then run:

```bash
idf.py set-target esp32
idf.py build
```

The app uses the repository's existing 4 MiB `partitions.csv` layout, with the
factory application at `0x10000`. Confirm the selected GPIO and external
4.7 kΩ pull-up before flashing. Write only the application image:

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

- `DS18B20 1-Wire bus initialized on the configured GPIO`.
- One `Discovered DS18B20` line per detected ROM address.
- Repeated `substrate_temperature=... C status=VALID` lines for a working
  sensor, or explicit per-device/bus errors when a sensor is absent or invalid.

The production provider has already returned owner-confirmed physical readings.
This standalone application remains a separate diagnostic path; capture its
serial log and extended stability evidence before marking the hardware phase
fully accepted or starting the next hardware phase.

See [`docs/hardware/ds18b20-substrate-temperature.md`](../../../docs/hardware/ds18b20-substrate-temperature.md)
for the complete hardware bring-up and acceptance guide.
