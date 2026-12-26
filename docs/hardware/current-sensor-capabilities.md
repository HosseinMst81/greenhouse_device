# Current Sensor Capabilities

**Updated:** 2026-12-26  
**Firmware branch:** `feat/ds18b20-production-integration`

The ESP32 firmware can now acquire ambient air temperature, ambient relative
humidity and substrate temperature from physical sensors in the same sampling
cycle.

| Measurement | Sensor | Metric | Current connection | Status |
| --- | --- | --- | --- | --- |
| Ambient air temperature | AM2301 / DHT21 | `temp_ambient_1` (`celsius`) | GPIO4 / board D4 | Initial physical readings confirmed |
| Ambient relative humidity | AM2301 / DHT21 | `humidity_ambient_1` (`percent`) | GPIO4 / board D4 | Initial physical readings confirmed |
| Substrate temperature | DS18B20 | `temp_probe_1` (`celsius`) | GPIO18 / board D18 | Owner-confirmed physical temperature reading |
| Carbon dioxide | No physical CO₂ sensor integrated | `co2_level` (`ppm`) | — | Not connected; no value is fabricated |

The local, Git-ignored `sdkconfig` sets
`CONFIG_GREENHOUSE_DS18B20_DATA_GPIO=18`, matching the owner's D18 DATA
connection. The checked-in Kconfig default remains GPIO32 for other board
configurations. Preserve the local override when rebuilding this device.

The production physical provider initializes AM2301 and then attempts to start
the optional DS18B20 bus. One valid discovered DS18B20 is mapped to
`temp_probe_1`. If the probe is missing, multiple devices are discovered, or a
reading is invalid, that metric is omitted and the valid AM2301 readings remain
available. Host tests cover this fallback and the four-reading batch capacity.

The sampling task sends the readings through the existing telemetry pipeline:
validation, durable Flash journal, MQTT delivery and Backend terminal ACK. The
firmware integration and host tests are implemented. The owner has confirmed
physical DS18B20 temperature acquisition; a captured end-to-end Backend record
containing `temp_probe_1`, its terminal `DONE` ACK and extended sensor stability
evidence are still pending in the acceptance record.

The application already recognizes `temp_probe_1` as a Celsius gauge and labels
it **Substrate temperature** in the environmental overview and historical
channels. See [the DS18B20 bring-up guide](ds18b20-substrate-temperature.md)
and [the hardware acceptance status](bring-up-status.md) for wiring and the
remaining verification evidence.
