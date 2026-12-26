# Greenhouse DS18B20 driver

This component is the reusable substrate-temperature sensor driver. It wraps
Espressif's `espressif/ds18b20` device driver and its `onewire_bus` RMT backend;
it does not implement timing-critical 1-Wire signaling itself.

## API and behavior

- `greenhouse_ds18b20_init()` allocates an RMT-backed bus on a validated GPIO.
- `greenhouse_ds18b20_discover()` performs 1-Wire ROM search, retains up to
  eight DS18B20 family (`0x28`) addresses and returns `ESP_ERR_NOT_FOUND` when
  no supported device is present.
- `greenhouse_ds18b20_read_all()` rediscovers devices, triggers a shared
  conversion, then reads each sensor. The overall return value describes bus
  and discovery success; inspect each reading's `status` before using its
  temperature. CRC errors and the driver's uninitialized 85 °C power-on state
  remain invalid. Values outside -55 °C to 125 °C and non-finite values are
  rejected.
- `greenhouse_ds18b20_deinit()` releases sensor handles, bus resources and the
  wrapper context.

The API serializes access to the bus. The component is independent of sampling,
networking, telemetry and persistence. `CONFIG_GREENHOUSE_DS18B20_DATA_GPIO`
defaults to GPIO32. The owner's current device overrides it to GPIO18 (board
label D18) in the ignored local `sdkconfig`, where physical substrate-temperature
readings have been confirmed. Verify the selected pin against the carrier-board
pinout before using another board.

Use a three-wire powered DS18B20 with a 4.7 kΩ external DQ-to-3V3 pull-up. The
internal pull-up is only an assist. Do not use 5 V logic or infer the sensor
pinout from wire colors.

For the complete board wiring, safe standalone test procedure and acceptance
gates, see [`docs/hardware/ds18b20-substrate-temperature.md`](../../docs/hardware/ds18b20-substrate-temperature.md).
