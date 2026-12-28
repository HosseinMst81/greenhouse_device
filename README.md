# Smart Greenhouse Device

ESP32 firmware for connecting a greenhouse device to the Smart Greenhouse
Backend. The firmware provides Wi-Fi connectivity, UTC time sync, MQTT
commissioning, a flash-backed telemetry delivery queue, and configurable
periodic acquisition through a sensor-provider interface. The development-only
synthetic provider emits complete, gradually varying measurements; an optional
physical AM2301/DHT21 provider reads temperature and humidity through the ESP32
RMT peripheral.

This guide is the starting point for firmware developers and hardware
integrators. It describes the checked-in implementation. Hardware details that
have not been confirmed are called out explicitly rather than guessed.

## Project status

| Area | Current state |
| --- | --- |
| MCU target | ESP32, `CONFIG_IDF_TARGET="esp32"` |
| Flash | 4 MiB layout, with a 1.5 MiB factory app and a dedicated telemetry data partition |
| Framework | ESP-IDF 6.1.1 in `dependencies.lock` (component manifest requires ESP-IDF 6.1 or newer) |
| Network | Wi-Fi station mode; configure a 2.4 GHz network |
| Transport | MQTT 3.1.1, QoS 1, TLS and certificate verification enabled by default |
| Identity | Backend-provisioned Device UUID and Device API key |
| Telemetry | Backend Protocol v2, UUIDv4 packet identity, persistent local journal, periodic sampling task, background delivery and terminal ACK handling |
| Sensors and GPIO | AM2301/DHT21 is physically tested on GPIO4; DS18B20 substrate-temperature readings are owner-confirmed on board pin D18 / ESP32 GPIO18. The local `sdkconfig` selects GPIO18; the reusable component Kconfig default remains GPIO32. |
| Hardware acceptance | AM2301 initial two-reading integration passed; extended stability remains open. DS18B20 physical temperature acquisition is confirmed; durable Backend delivery and extended stability acceptance remain open. Relay Channel 1 is configured for GPIO16 (D16, owner-wired); electrical compatibility and physical click test remain pending. |

The repository does not identify the exact ESP32 module/development-board model,
revision, antenna arrangement, power supply, or full connector pinout. The owner
has physically connected AM2301 DATA to GPIO4 (board label D4) and supplied two
valid readings, and has confirmed DS18B20 substrate-temperature readings with
DATA on board pin D18 (ESP32 GPIO18). The local `sdkconfig` selects GPIO18;
GPIO32 remains the component's default for a different board configuration.
Confirm connector mappings against the actual board silkscreen/vendor pinout.

## System workflow

```mermaid
flowchart TD
    A[Power on / ESP-IDF app_main] --> B[Validate local Device and broker settings]
    B --> C[Mount telemetry flash partition and recover journal]
    C --> D[Start Wi-Fi station and acquire IP]
    D --> E[Synchronize UTC clock with SNTP]
    E --> F{Initial SNTP synchronized?}
    F -->|Yes| G[HTTP GET /livez diagnostic]
    F -->|No| H[Start background SNTP retry]
    G --> I[Start MQTT TLS session]
    H --> I
    I --> J{MQTT connected?}
    J -->|Yes| K{Validation-only credential and commissioning flag enabled?}
    K -->|Yes| L[Publish commissioning validation]
    L --> M[Wait for broker PUBACK and validation session disconnect]
    M --> N[Reconnect as operational Device]
    K -->|No| O[Continue as operational Device]
    J -->|No| P[Delivery task waits and retries]
    N --> Q[Start telemetry delivery task]
    O --> Q
    P --> Q
    Q --> R[Read trusted UTC and durably expire overdue packets]
    R --> S{Any packets expired?}
    S -->|Yes| R
    S -->|No| T[Check MQTT connection and ACK subscription]
    T --> U[Subscribe to device ACK topic; require SUBACK]
    U --> V[Read oldest pending immutable journal record]
    V --> W[Publish telemetry at QoS 1]
    W --> X[Wait for broker PUBACK]
    X --> Y[Wait for matching Backend DONE or DROP]
    Y -->|DONE| Z[Commit completed state]
    Y -->|DROP| AA[Commit terminal dropped state and bounded reason]
    Y -->|Timeout / disconnect| AB[Commit retry state and back off]
    AB --> R
    Z --> R
    AA --> R
    SENSOR[Configured sensor provider] --> SAMPLE[Periodic acquisition task]
    SAMPLE --> SUBMIT[greenhouse_telemetry_submit_batch]
    SUBMIT --> VALIDATE[Validate, serialize and persist packet]
    VALIDATE --> R
```

`PUBACK` means the MQTT broker accepted the QoS 1 publish. Only the matching
application-level Backend outcome completes or terminally drops a record. The
delivery task processes one application packet at a time and correlates terminal
Backend ACKs using the immutable UUIDv4 `messageId` stored with each packet.

## Repository map

| Path | Responsibility |
| --- | --- |
| `main/main.c` | Firmware startup and component orchestration |
| `components/greenhouse_wifi/` | Wi-Fi station lifecycle and IP events |
| `components/greenhouse_time/` | SNTP synchronization, bounded runtime retry and trusted UTC timestamps |
| `components/greenhouse_http/` | HTTP health diagnostic (`GET /livez`) |
| `components/greenhouse_mqtt/` | MQTT/TLS transport, QoS acknowledgements, subscriptions and reconnect |
| `components/greenhouse_validation/` | Backend connectivity validation message and session transition |
| `components/greenhouse_telemetry/` | Packet validation, durable queue, journal and delivery task |
| `components/greenhouse_sampling/` | Periodic scheduler, sensor-provider interface and opt-in simulator |
| `components/greenhouse_ds18b20/` | Reusable RMT-backed 1-Wire DS18B20 substrate-temperature driver |
| `components/greenhouse_gpio_output/` | Disabled-by-default GPIO output abstraction and bounded local indicator test |
| `components/greenhouse_relay/` | Four-channel logical relay API (Channel 1 mapped to configurable GPIO16 in the current local profile), bounded startup click test, and UART serial command interface |
| `examples/hardware/ds18b20_test/` | Standalone DS18B20 serial hardware-test application |
| `docs/commissioning.md` | Backend provisioning and commissioning workflow |
| `docs/network-and-configuration-verification.md` | Repeatable host, port, TLS, build-config and device partition checks |
| `docs/hardware-and-bringup.md` | Hardware facts, bench setup and first-flash procedure |
| `docs/hardware/ds18b20-substrate-temperature.md` | DS18B20 wiring, standalone test, safe flashing and acceptance guide |
| `docs/hardware/relay-1-control.md` | Relay Channel 1 GPIO mapping, electrical review, serial commands and hardware acceptance gates |
| `docs/hardware/current-sensor-capabilities.md` | Current physical sensor capability and acceptance status |
| `docs/telemetry-delivery-reliability.md` | Queue format, delivery semantics, recovery and limitations |
| `docs/physical-acceptance-runbook.md` | Repeatable physical, Backend and fault-injection acceptance procedure |
| `docs/acceptance-evidence.md` | Requirement-to-evidence matrix and final acceptance gates |
| `tests/host/` | Native host-side protocol and journal tests |

Component guides sit beside their implementation. Public interfaces are under
each component's `include/` directory.

## Requirements

- ESP32 target hardware with at least 4 MiB flash, matching `partitions.csv`.
- USB data cable and a serial port supported by the board's USB/UART bridge.
- A 2.4 GHz Wi-Fi network with DNS and outbound access to the configured
  Backend, MQTT broker, and SNTP server.
- Backend-provisioned Device UUID, raw Device API key, MQTT broker hostname and
  port, and the appropriate broker trust chain.
- ESP-IDF 6.1.1 and its Python/toolchain dependencies. The component manifests
  declare ESP-IDF 6.1 or newer; the lock file records the tested dependency set.
- A C compiler for the native host tests (Apple Clang or GCC).

See [Hardware and bring-up](docs/hardware-and-bringup.md) for the known board
constraints, serial-port discovery, and bench procedure.

## Configure, build and flash

From the project root on macOS, activate the ESP-IDF environment. Adjust the
activation script path if ESP-IDF was installed elsewhere:

```bash
source "$HOME/.espressif/v6.1.1/esp-idf/export.sh"
idf.py --version
idf.py set-target esp32
idf.py menuconfig
```

Use the ESP-IDF `export.sh` from the installed framework. Older generated
activation scripts can point at the retired `tools/python/.../venv` path and
produce an interpreter warning when ESP-IDF expects the versioned environment
under `~/.espressif/python_env/`. If `(venv)` from another Python project is
active, open a clean terminal before sourcing `export.sh`.

In `menuconfig`, configure the values under **Greenhouse Wi-Fi Configuration**,
**Greenhouse MQTT Configuration**, and **Greenhouse Time Configuration**. Set
the Backend base URL under **Greenhouse HTTP Configuration** if the health-check
endpoint is hosted somewhere other than the checked-in default. Keep MQTT TLS
and certificate verification enabled for normal deployments. The detailed
settings and credential handling rules are in
[Commissioning](docs/commissioning.md).

Build and run the host tests:

```bash
idf.py build
tests/host/run.sh
```

Find the serial device and flash the board (replace the example port):

```bash
ls /dev/cu.*
idf.py -p /dev/cu.usbserial-XXXX flash monitor
```

On Linux, serial devices commonly appear under `/dev/ttyUSB*` or `/dev/ttyACM*`.
Use the port exposed by the actual board. Close other serial monitors before
flashing.

The checked-in partition table reserves the `telemetry` data partition for the
durable journal. Changing the partition layout or erasing flash can destroy
queued telemetry. Treat `idf.py erase-flash` as a data-destructive operation and
use it only when the queue contents may be discarded.

## Configure the device

Open `idf.py menuconfig` and set these local values:

| Menu | Setting | Required value |
| --- | --- | --- |
| Greenhouse Wi-Fi | Wi-Fi SSID / Password | Target 2.4 GHz network credentials |
| Greenhouse MQTT | Provisioned Device ID | UUID returned by Backend provisioning |
| Greenhouse MQTT | Newly provisioned Device API key | Raw key returned by the same provisioning operation |
| Greenhouse MQTT | Broker hostname / port | Endpoint supplied for the Backend environment |
| Greenhouse MQTT | TLS verification | Enabled for TLS deployments (default) |
| Greenhouse Time | SNTP server | Reachable time server (default `pool.ntp.org`) |
| Greenhouse HTTP | Backend base URL | URL used only for the `/livez` diagnostic |

Device identity and broker values are intentionally empty in the checked-in
defaults. They must be provisioned and supplied locally. The API key is stored
in the Git-ignored `sdkconfig`; never commit or share `sdkconfig`, credential
exports, or logs containing secrets. The public broker Root CA certificate is
tracked at `components/greenhouse_mqtt/certs/broker_ca.pem` and embedded in the
firmware; its private signing key is stored outside this repository. See the
MQTT component guide and [Commissioning](docs/commissioning.md) for trust-anchor
handling and fingerprint verification.

## Telemetry contract

The device publishes a version-2 JSON batch to
`devices/{deviceId}/telemetry` at QoS 1 and subscribes to
`devices/{deviceId}/ack` at QoS 1. Each batch gets a canonical UUIDv4
`messageId` before it is committed to Flash. Retries publish the exact persisted
packet. A terminal ACK must carry the same `messageId`; `recordedAt` is sample
time and is not used for correlation. See the authoritative [Backend Telemetry
Protocol v2](https://github.com/HosseinMst81/Smart-Greenhouse-Platform-/blob/integration/backend/doc/Telemetry-Protocol-v2.md).

The opt-in synthetic provider emits gradually varying measurements within these
bounded development ranges:

| Metric | Synthetic range | Unit |
| --- | ---: | --- |
| `temp_ambient_1` | 21–23 | °C |
| `humidity_ambient_1` | 88–92 | % |
| `co2_level` | 800–1200 | ppm |

These are synthetic development values, not readings from attached sensors or
agricultural control recommendations. Production Kconfig defaults to no sensor
provider. Use `scripts/configure-telemetry-profile.sh 15` or `... 60` to create a
local profile that explicitly enables the synthetic provider and builds the
selected interval without source edits. The generated `sdkconfig.dev-*` files
preserve the current local Device credentials and are Git-ignored. The physical
physical provider is separately selected with
`GREENHOUSE_SENSOR_PROVIDER_PHYSICAL`. AM2301 uses GPIO4; the optional DS18B20
uses `CONFIG_GREENHOUSE_DS18B20_DATA_GPIO`. The checked-in default is GPIO32,
while this device's local `sdkconfig` selects GPIO18 (board label D18). A single
valid probe publishes `temp_probe_1` in Celsius alongside `temp_ambient_1` and
`humidity_ambient_1`. Missing or invalid probe readings are omitted, and the
provider does not invent a CO₂ reading. The automatic task waits one full
configured interval before its first sample and then uses monotonic no-catch-up
scheduling. See [current sensor capabilities](docs/hardware/current-sensor-capabilities.md).

The queue retains the original serialized packet for retries, recovers records
after reboot, and stores Backend `DROP` outcomes as terminal records with only
their bounded reason code. `DONE`, `DROP`, and `EXPIRED` records are reclaimed
during journal compaction. Expiration runs whenever trusted UTC is available,
before the delivery task checks MQTT connectivity. If initial SNTP fails, a
background task retries at 5, 10, 20, 40, 80, 160 and then 300 second intervals
until synchronization succeeds. The retry task makes trusted UTC available to
telemetry without a reboot. Its trust flag is reset on every boot.

The queue's current limits are 300 record slots and 16 KiB per serialized packet,
further bounded by the dedicated flash partition. At the 60-second default this
provides five hours of 237-byte three-reading batches, including a 25% margin
over the four-hour target. At 15 seconds it provides 75 minutes. Larger packets
are limited by journal byte capacity. Queue-full and flash errors are reported;
pending records are never overwritten. See
[`docs/telemetry-delivery-reliability.md`](docs/telemetry-delivery-reliability.md)
for the full storage, RAM and Flash-write calculations.

## Verification and known gaps

Run `tests/host/run.sh` after building once so ESP-IDF Component Manager has
resolved the `espressif/cjson` dependency. The tests cover packet and ACK
validation, lifecycle transitions, persistent journal recovery, interrupted
writes, capacity and compaction behavior.

The 2026-12-14 physical run verified synthetic sampling, Flash admission,
TLS/MQTT delivery, Backend persistence and terminal ACK retirement on the
ESP32. The owner has since confirmed physical DS18B20 temperature acquisition
on D18/GPIO18. Host tests cover AM2301 decoding, DS18B20 provider mapping and
fallback, and batch validation; they do not establish physical sensor accuracy,
extended stability or end-to-end Backend delivery of `temp_probe_1`. The optional
GPIO output bench remains disabled; its carrier-board availability and indicator
circuit are unverified.

## Developer workflow

1. Read this README and the component guide for the code being changed.
2. Read the relevant design note in `docs/` before changing wire contracts,
   persistent storage, commissioning, or board configuration.
3. Keep hardware credentials and local `sdkconfig` values out of Git.
4. Add focused host tests for protocol, lifecycle, and journal behavior.
5. Build with the pinned ESP-IDF environment and run `tests/host/run.sh`.
6. For hardware-facing changes, record the exact board revision, wiring,
   firmware commit, test setup, and observed serial milestones in the change
   report.

For the physical workflow, start with
[Hardware and bring-up](docs/hardware-and-bringup.md). For the Backend sequence,
see [Commissioning](docs/commissioning.md).
