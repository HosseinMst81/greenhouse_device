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

The physical board is 4 MB. The checked-in defaults select 4 MB flash and the
1.5 MB single-app partition. An isolated ESP-IDF 6.1.1 build using those
settings produced a 1,046,384-byte application image. The `factory` partition
is 1,536,000 bytes, leaving 489,616 bytes (about 31.9%) free.

`sdkconfig.defaults` now selects the actual 4 MB flash size and ESP-IDF's
1.5 MB single-app partition. Existing local `sdkconfig` values take precedence
until changed. In `idf.py menuconfig`, set **Serial flasher config → Flash size**
to **4 MB** and **Partition Table → Single factory app (large)**, save, then
rebuild. The layout retains the single-app/no-OTA design.

## Build and physical verification

From macOS, configure the local values first, then build and flash:

```bash
cd /path/to/greenhouse_device
source "$HOME/.espressif/tools/activate_idf_v6.1.1.sh"
idf.py menuconfig
idf.py build
tests/host/run.sh
idf.py -p /dev/cu.usbserial-XXXX flash monitor
```

Replace `/dev/cu.usbserial-XXXX` with the serial device reported by `ls
/dev/cu.*`. Compilation and host tests do not prove that the board, broker, or
Backend accepted the flow.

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

The firmware expects the Backend's version-1 JSON terminal ACK on
`devices/{deviceId}/ack`. For example:

```json
{
  "version": 1,
  "recordedAt": "2026-12-11T00:00:00.000Z",
  "outcome": "DROP",
  "reason": "NO_VALID_READINGS",
  "rejected": [
    { "metric": "co2_level", "value": 1200, "reason": "OUT_OF_RANGE" }
  ]
}
```

`version`, `recordedAt`, and `outcome` are required. The only accepted outcomes
are `DONE` and `DROP`. `reason` and `rejected` are optional; when present,
`rejected` contains objects with string `metric`, numeric `value`, and string
`reason`. The device-specific topic supplies device identity. Since the ACK has
no message ID, Firmware correlates it using the packet's exact `recordedAt`
timestamp and permits only one telemetry packet in flight per device. This
correlation depends on the Backend echoing the packet timestamp exactly and
cannot distinguish two packets from the same device with an identical
timestamp; serializing packets avoids that ambiguity in the current flow.

An MQTT PUBACK confirms broker receipt only. A matching application `DONE` or
`DROP` is required before Firmware reports the Backend outcome. Verify the
readings in Backend telemetry history after `DONE`; the application ACK alone
is not a substitute for checking the target environment's stored data.

Backend activation and persisted readings cannot be verified from this firmware
repository. No physical ESP32 test has been performed by this implementation.
