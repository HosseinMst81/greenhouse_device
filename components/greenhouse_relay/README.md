# Greenhouse relay control

This component provides a logical four-channel relay API and a UART0 command
interface. The current hardware profile configures only Channel 1 on
`CONFIG_GREENHOUSE_RELAY_GPIO` (GPIO16 / D16 in the local profile);
Channels 2–4 return `ESP_ERR_NOT_SUPPORTED` until their pins are deliberately
assigned and reviewed.

The current driver uses an active-low input: logical ON maps to GPIO LOW and
logical OFF maps to GPIO HIGH. The owner confirmed that briefly grounding IN1
actuates the relay; the exact input circuit and direct-drive electrical margin
still need confirmation. The reusable Kconfig
default for `CONFIG_GREENHOUSE_RELAY_GPIO_ENABLE` remains disabled, while the
current local `sdkconfig` enables it on GPIO16. The owner reports wiring D16
to IN1. GPIO4 is reserved for AM2301 and GPIO18 for DS18B20. GPIO16 is available
on the stated ESP32-WROOM-32 profile but can be used by PSRAM on other module
variants; confirm the fitted module.
Never connect an input that can pull the ESP32 pin above 3.3 V; use a suitable
transistor/level interface if the relay board's IN1 circuit is not 3.3 V
compatible.

The public API is in `include/greenhouse_relay.h`:

- `greenhouse_relay_init()` initializes Channel 1 OFF when GPIO control is
  enabled. The local profile leaves the startup click test disabled so the
  relay does not cycle unexpectedly on every reboot.
- `greenhouse_relay_set(channel, state)` accepts logical ON/OFF values.
- `greenhouse_relay_get_state(channel, &state)` returns the last successfully
  commanded state.
- `greenhouse_relay_console_start()` registers the `relay` command on UART0.

The UART console supports `relay on`, `relay off`, `relay toggle`, and
`relay status`. GPIO16 is configured for both input and output because
`gpio_get_level()` samples the pad input path, not the output latch. The output
pad is sampled after a 1 ms settling interval;
readback mismatch is reported as an error rather than silently accepting a
command that the GPIO pad did not follow.

The software state is the last successfully commanded state; it is not relay
contact feedback. Each command reads GPIO16 back and returns
`ESP_ERR_INVALID_RESPONSE` if the pad does not match the requested level. The
optional bounded startup test remains available for isolated bench testing,
but is disabled in the local runtime profile.
