# Relay 1 hardware control

## Current configuration

| Item | Selection |
| --- | --- |
| MCU | ESP32-WROOM-32 / ESP32-D0WD-V3 |
| Framework | ESP-IDF 6.1.1 |
| Relay board | Four-channel, 5 V module; exact PCB/model/revision pending confirmation |
| Relay supply | Independent regulated 5 V adapter |
| Channel under test | Channel 1 only |
| Control signal | GPIO16 (D16, owner-connected) |
| Current firmware assumption | Active-low; ON / OFF = LOW / HIGH |
| Relay contacts | COM/NO/NC left disconnected during this test |

The firmware exposes a four-channel API, but only Channel 1 is mapped. Channels
2–4 are not initialized and return `ESP_ERR_NOT_SUPPORTED`. GPIO selection is
controlled by `CONFIG_GREENHOUSE_RELAY_GPIO`; the current local profile selects
GPIO16. The owner reports connecting D16 to IN1, with common ground and relay
VCC supplied from a separate 5 V source. GPIO4 is already used by AM2301 and
GPIO18 by DS18B20, so neither is available for the relay. GPIO16 is appropriate
for the stated ESP32-WROOM-32 profile; some ESP32-WROVER variants use GPIO16/17
for PSRAM.

## Electrical review — direct GPIO drive is not yet approved

The exact relay-board model, PCB revision and input schematic have not been
confirmed. The owner verified that briefly connecting IN1 to GND actuates the
relay, so the firmware uses active-low behavior.
The available evidence does not establish whether IN1 is driven through an
optocoupler, transistor, series resistor, high/low trigger selector, or another
input circuit, nor its actual current when connected to a 3.3 V GPIO.

Espressif's ESP32 datasheet lists a typical low-level sink point of 28 mA at
`VOL=0.495 V`; this is a typical electrical characteristic, not a guaranteed
minimum output-current rating. A reported 20 mA relay input is close enough to
that typical point that it cannot establish a safe direct-drive design by
itself. The module's 5 V supply and relay-coil current are separate from the
IN1 input current and must not be conflated.

Published specifications for visually similar generic four-channel boards
are inconsistent: one optocoupled module guide specifies 5 mA trigger current
and recommends a 3.3 V-to-5 V level converter for 3.3 V controllers; another
four-channel board listing specifies 15–20 mA per input. These examples show
why the exact E5VRELAY4 input circuit and resistor values must be identified;
they are not specifications for this E-Gitek board. See the [5 V relay module
input guide](https://www.phippselectronics.com/support/5v-2-4-8-channel-relay-modules-with-optocoupler-users-guide/)
and [four-channel optocoupled module listing](https://calcuttaelectronics.com/product/4-channel-relay-module-5v-with-optocoupler/).

The GPIO is configured for both input and output: ESP-IDF's `gpio_get_level()`
samples the pad input path, which must be enabled even while the pin is driving
an output. The driver also waits 1 ms before pad readback to allow the output
and input network to settle. Pad readback remains a diagnostic of the GPIO voltage; it is
not feedback from the relay contacts. The owner has confirmed the relay's
active-low trigger by briefly grounding IN1. Final acceptance of direct GPIO16
control requires observing both ON and OFF through the firmware commands.

The ESP32 GPIO is not 5 V tolerant. Never connect a 5 V signal to GPIO16. The
relay board's 5 V coil supply must remain independent as planned. Do not connect
COM/NO/NC to a load during firmware bring-up.

## GPIO16 pin selection

The owner has identified the physical D16 pin and connected it to relay IN1.
The firmware local `sdkconfig` selects GPIO16 and PSRAM is disabled in this
build. The carrier-board model and exact D16 routing still need confirmation.

## Boot and runtime behavior

When `CONFIG_GREENHOUSE_RELAY_GPIO_ENABLE` is enabled, initialization preloads
the inactive HIGH output latch, configures only the selected GPIO16 as an
output, and writes HIGH again. The relay is then logically OFF. In the current
local profile, `CONFIG_GREENHOUSE_RELAY_STARTUP_TEST` is disabled; the relay
stays OFF at boot and is controlled manually from the UART console. GPIO pad
readback is sampled after a 1 ms settling interval. If pad readback does not
match a command, the command reports an error. Internal pulls are disabled.
Software cannot control GPIO16
during reset or before application startup, so the external input circuit must
hold IN1 inactive throughout power-up, reset and brownout. A hardware pull-up
appropriate to the verified IN1 circuit is required. Software state reports
the last successful command; there is no contact-feedback input.

## Serial commands

The ESP-IDF UART console runs on the configured console UART (the current
configuration is UART0 at 115200 baud). After flashing and opening the monitor,
enter:

```text
relay help
relay on
relay off
relay toggle
relay status
```

Expected output with GPIO control enabled:

```text
[RELAY] Channel 1 is now ON
[RELAY] GPIO16 output: LOW (active)
[RELAY] Channel 1 is now OFF
[RELAY] GPIO16 output: HIGH (inactive)
[RELAY] Channel 1 commanded state: OFF
[RELAY] GPIO16 physical readback: HIGH (1)
```

If GPIO control is disabled, `relay on`, `relay off`, and `relay status` print
an explicit unavailable/error message. `relay help` is always available.

## Build, flash and monitor

From the project root with ESP-IDF 6.1.1 activated:

```bash
idf.py menuconfig
```

Under **Greenhouse Relay Control**, enable **Enable direct relay GPIO control**
and select **Relay Channel 1 GPIO number = 16**. Keep **Run bounded Relay
Channel 1 click test at startup** disabled; normal operation is controlled
interactively through the serial commands. The current local `sdkconfig`
selects these settings. Confirm the board/module variant
and electrical interface before powering the GPIO connection, then build/flash
the normal application:

```bash
idf.py build
idf.py -p /dev/cu.usbserial-XXXX flash monitor
```

Replace the serial path with the port reported by `ls /dev/cu.*`. Do not erase
the flash; the telemetry journal is stored in a separate partition.

## Acceptance status

Software behavior can be checked by building and reviewing the polarity and
channel validation paths. Physical acceptance still requires the owner to
verify the exact relay input circuit, measure or otherwise confirm IN1 current
at the intended logic levels, confirm GPIO16 is available on the fitted module,
and observe OFF/ON/OFF transitions with COM/NO/NC disconnected. Verify the
inactive level during power-up, reset and brownout with an appropriate meter or
logic probe. A successful firmware build does not constitute hardware
acceptance.

Reference: [Espressif ESP32 Series Datasheet, DC characteristics](https://documentation.espressif.com/ESP32_datasheet_en.pdf#page=52).
