# ESP32 MQTT commissioning and batch telemetry

## Startup sequence

`main.c` coordinates the existing Wi-Fi, HTTP health check, and SNTP components
with the new MQTT, validation, and telemetry components:

1. Validate the provisioned Device ID, Device API key, and broker endpoint.
2. Initialize Wi-Fi, scan, connect, and wait for DHCP.
3. Synchronize UTC time with SNTP.
4. Run the existing generic HTTP `GET /livez` diagnostic.
5. Connect to MQTT with the Device ID as client ID and username and the raw
   Device API key as password.
6. Publish the version-1 connectivity validation message to
   `devices/{deviceId}/validation` at QoS 1.
7. Wait for the broker PUBACK, then for Backend session invalidation.
8. Reconnect with the same Device identity using bounded exponential backoff
   and jitter.
9. Subscribe to `devices/{deviceId}/ack` at QoS 1 and require a successful
   SUBACK before sending operational telemetry.
10. Publish one version-1 batch containing all three simulated readings to
    `devices/{deviceId}/telemetry` at QoS 1.
11. Wait for the broker PUBACK and then the terminal Backend ACK.

The MQTT component handles only generic transport and message lifecycle. The
validation component owns commissioning transitions, while telemetry owns
metric checks, packet construction, and terminal ACK handling.

## Local configuration

After Backend provisioning has completed, open `idf.py menuconfig` and set
**Greenhouse MQTT Configuration**:

| Setting | Value to supply |
| --- | --- |
| Provisioned Device ID (UUID) | Device UUID returned by provisioning |
| Provisioned Device API key | New raw Device API key returned by provisioning |
| MQTT broker hostname or IP address | Broker host for the target environment |
| MQTT broker port | Broker port supplied for the target environment |
| Require TLS with broker certificate verification | Enabled when the broker uses TLS |
| MQTT keepalive | Match the Backend broker policy; default 60 seconds |
| Connection timeout | Default 20 seconds |
| Reconnect attempts | Default 5 attempts, bounded delay 1–16 seconds plus jitter |

The Device ID and new API key are intentionally blank by default. The API key
uses a new Kconfig symbol so a legacy local key setting cannot be reused by
this firmware. Enter only the key returned by the current provisioning
operation. It is kept in the Git-ignored local `sdkconfig` and is never printed
by application code. Do not share `sdkconfig`, config dumps, or logs that
contain local Wi-Fi or Device credentials.

TLS uses the ESP-IDF trusted certificate bundle by default. For a private
broker CA, place its PEM chain at
`components/greenhouse_mqtt/certs/broker_ca.pem`; this local file is ignored by
Git and embedded in the firmware. Certificate verification remains enabled.

The existing Wi-Fi SSID/password and SNTP server remain configured through
their existing component menus. The existing HTTP base URL is used only for the
health diagnostic; normal telemetry no longer uses HTTP POST.

## Flash and partition configuration

The physical board is 4 MB, but the checked-in local `sdkconfig` currently
selects 2 MB flash and the standard 1 MB single-app partition. The current
MQTT/TLS image is approximately 1.04 MB, leaving only about 7.8 KB (1%) in that
partition. This is too little headroom for a reliable follow-on firmware build.

`sdkconfig.defaults` now selects the actual 4 MB flash size and ESP-IDF's
1.5 MB single-app partition. Existing local `sdkconfig` values take precedence
until changed. In `idf.py menuconfig`, set **Serial flasher config → Flash size**
to **4 MB** and **Partition Table → Single factory app (large)**, save, then
rebuild. The partition change is justified by the measured application size
and the board's 4 MB flash. The isolated 4 MB build produced a 1,046,384-byte
image with 32% free in the 1.5 MB application partition. It retains the
single-app/no-OTA layout.

## Build and physical verification

From macOS, configure the local values first, then build and flash:

```bash
cd /Users/mcb/Documents/projects/smart-greenhouse-embeded/greenhouse_device
source "$HOME/.espressif/tools/activate_idf_v6.1.1.sh"
idf.py menuconfig
idf.py build
idf.py -p /dev/cu.usbserial-10 flash monitor
```

Use the actual serial device path if it differs. The Product Owner must perform
the physical flash and serial check; compilation and host tests do not prove
that the board, broker, or Backend accepted the flow.

Run the host-side protocol tests with:

```bash
tests/host/run.sh
```

These tests cover UTC timestamp validation, exact validation JSON construction,
batch serialization (including the 32-reading limit, duplicates, invalid
metric syntax, non-finite values, and short buffers), terminal ACK parsing,
and bounded reconnect delay/jitter calculations.

## Expected serial milestones

The exact timestamps, IP address, and MQTT message identifiers will vary. The
important milestones should appear in this order:

```text
GREENHOUSE_MAIN: Smart Greenhouse Device Starting...
GREENHOUSE_MQTT: Local Device identity and MQTT endpoint configuration are present
GREENHOUSE_WIFI: Got IP: ...
GREENHOUSE_TIME: UTC time synchronized successfully
GREENHOUSE_HTTP: HTTP GET completed successfully
GREENHOUSE_MQTT: Broker connection established; authenticated MQTT session is active
GREENHOUSE_VALIDATION: Published validation connectivity_check (qos=1, ...)
GREENHOUSE_MQTT: MQTT PUBACK received for message id=...
GREENHOUSE_VALIDATION: Validation session disconnected; reconnecting ...
GREENHOUSE_MQTT: Reconnect attempt ...
GREENHOUSE_MQTT: MQTT reconnect succeeded on attempt ...
GREENHOUSE_MQTT: Subscribed to devices/.../ack at qos=1
GREENHOUSE_TELEMETRY: Constructed one batch packet: readings=3, bytes=...
GREENHOUSE_MQTT: MQTT PUBACK received for message id=...
GREENHOUSE_TELEMETRY: Received Backend terminal ACK: DONE
GREENHOUSE_MAIN: Backend terminal ACK confirmed: DONE
```

An MQTT PUBACK is only broker receipt. The firmware currently expects a
version-1 JSON terminal ACK on the device-specific ACK topic, with integer
`version`, matching `recordedAt`, and `outcome` equal to `DONE` or `DROP`.
Optional `reason` is a string and optional `rejected` is an array of objects
containing `metric` (string), `value` (number), and `reason` (string). A `DONE`
ACK is the Backend Worker outcome; database persistence still requires
Backend-side verification.

## Protocol item to confirm

The mission contract specifies the terminal values `DONE` and `DROP` but does
not include the ACK payload schema. The current implementation and host tests
use the JSON envelope described above, including `recordedAt` correlation.
Confirm that exact shape and correlation behavior with the Backend protocol
owner before the physical end-to-end run; update the parser and tests if the
Backend emits a different envelope.

Backend activation and persisted readings cannot be verified from this firmware
repository. No physical ESP32 test has been performed by this implementation.
