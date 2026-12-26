# ESP32-2432S028 touchscreen hardware test

Standalone ESP-IDF 6.1.1 test firmware for the selected integrated
ESP32-2432S028 board. It intentionally does not start Wi-Fi, MQTT, telemetry,
NVS application data, backend services or the production greenhouse app.

## Hardware profile (provisional until the delivered board is inspected)

This profile follows the ESP32-2432S028R family reference: ILI9341 SPI TFT and
XPT2046 resistive touch. The product listing photographs identify the PCB family
as ESP32-2432S028, but the delivered unit's PCB revision and fitted TFT controller
must still be confirmed before flashing. The panel driver is therefore a
provisional family match, not a physical acceptance claim.

| Function | Signal | Candidate GPIO |
|---|---|---:|
| TFT SPI | SCLK / MOSI / MISO | 14 / 13 / 12 |
| TFT control | CS / D-C / reset / backlight | 15 / 2 / tied to EN / 21 |
| Touch SPI | SCLK / MOSI / MISO | 25 / 32 / 39 |
| Touch control | CS / IRQ | 33 / 36 |

TFT and touch use separate SPI buses. GPIO36 and GPIO39 are input-only on the
classic ESP32; this is appropriate for touch IRQ and MISO. GPIO12, GPIO15 and
GPIO2 are strapping pins on the classic ESP32 and are connected to on-board TFT
signals on this family. The board's factory design must be checked for clean
boot behavior; do not add external loads to these signals. GPIO21 is also routed
to the exposed P3 connector as well as TFT backlight.

## Build

From this directory, with ESP-IDF 6.1.1 exported:

```sh
idf.py set-target esp32
idf.py build
```

The project references the repository's existing `partitions.csv` and requests
4 MiB flash. This is intentionally not the retailer's unverified 32 MB claim.
Do not change the production partition table for this test.

## Flash safety gate

Do not flash until all are true:

1. Photograph the delivered board front/back and verify the ESP32-2432S028 PCB
   marking and revision.
2. Confirm ILI9341 TFT and XPT2046 touch ICs, or update the selected drivers.
3. Confirm actual flash capacity is at least 4 MiB and the partition table is
   compatible with the board.
4. Confirm the USB/5 V power source and connector orientation. Use 3.3 V logic;
   never apply 5 V to an ESP32 GPIO.
5. Confirm the owner intends to test this board as a standalone HMI/controller
   during bring-up. This test does not define the eventual system topology.

Never run `erase-flash`. Do not flash the production application, alter NVS,
change the production partition table, or connect this board to the existing
greenhouse ESP32 during this isolated test.

## Serial and visual acceptance

At 115200 baud, expected logs identify ILI9341 and XPT2046 initialization,
then report five full-screen color fields, a geometry/text pattern, and touch
coordinates at 50 ms polling intervals. Validate:

- all five colors are correct (no red/blue swap or inversion);
- the full frame is visible with correct orientation and no clipping;
- rectangle, diagonal lines, circle and text render without corruption;
- touch press/release is stable and coordinates move monotonically across the
  panel; record corner/edge coordinates before applying calibration;
- reboot repeats the test without intermittent initialization failures.

The XPT2046 driver is configured to report averaged raw 12-bit ADC values
(0–4095) so the four corner measurements can be recorded before calibration.
Calibration/orientation is a separate acceptance step. No physical test has
been run by the coding agent.
