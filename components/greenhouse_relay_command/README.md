# Remote Relay Channel 1 command processor

This component implements the Device side of the Backend relay command protocol v1.
It is disabled by default and requires `CONFIG_GREENHOUSE_RELAY_GPIO_ENABLE`.

## Contract

| Direction | Topic | QoS | Retained |
|---|---|---:|---:|
| Backend → Device | `devices/{deviceId}/commands` | 1 | No |
| Device → Backend | `devices/{deviceId}/command-ack` | 1 | No |

The command JSON is strict and accepts only `version: 1`, `commandId`, `deviceId`,
`channel: 1`, `operation: ON|OFF`, `issuedAt`, and `expiresAt`. The topic and
payload Device ID must both match the MQTT-authenticated local Device ID. UTC
timestamps must use the firmware's canonical `YYYY-MM-DDTHH:MM:SS.mmmZ` form.
Execution is refused when trusted SNTP time is unavailable, the command is
expired, its issue time is too far in the future, or its validity window exceeds
120 seconds.

For a valid new command the Device publishes `ACCEPTED`, then `EXECUTING`, then
`SUCCEEDED` or `FAILED`. A successful terminal ACK includes `reportedState` only
after `greenhouse_relay_set()` has verified the GPIO input readback. This proves
the firmware GPIO output readback only; it does not prove relay-contact or load
feedback. The active-low mapping is ON=GPIO16 LOW and OFF=GPIO16 HIGH.

The last 16 terminal command results are stored in NVS. Re-delivery of a known
command ID with the same operation replays its terminal status without another
GPIO operation. Reuse of an ID with a different operation is rejected. Explicit
ON/OFF assignments are idempotent; there is no remote toggle operation.

The MQTT application event dispatcher supports multiple subscribers so the
telemetry ACK consumer and command consumer can coexist. SUBACK and PUBACK
waits are serialized because the generic transport has one shared acknowledgement
slot for each event type. The command consumer runs in its own FreeRTOS task;
the MQTT callback only copies bounded messages into its queue. The device command
topic is subscribed again after every MQTT connection generation and processing
starts only after a successful QoS 1 SUBACK.

The firmware also periodically posts an authenticated capability report to
`POST /api/v1/device/capabilities`. It contains the application version, protocol
version 1 and the single Relay Channel 1 profile (`gpioNumber: 16`,
`activeLow: true`). The Backend derives Device identity from `X-API-Key` and
records the report timestamp and authentication provenance.

## Development configuration

In ESP-IDF `menuconfig`, enable **Greenhouse Relay Control → Enable direct relay
GPIO control**, verify that the selected local hardware profile uses GPIO16, and
enable **Greenhouse Remote Relay Commands → Enable authenticated MQTT Relay
Channel 1 commands**. Keep the remote command option disabled in builds that are
not explicitly commissioned for the Development Backend. Keep MQTT TLS
certificate verification enabled and provision the Device's own credentials.

The capability report contains a Device API key and therefore requires a
verified HTTPS Backend URL. Set `CONFIG_GREENHOUSE_HTTP_BASE_URL` to an HTTPS
endpoint whose certificate matches the configured hostname. Publicly trusted
certificates use the ESP certificate bundle. For a local Development CA, place
the trusted root certificate at `components/greenhouse_http/certs/backend_ca.pem`
before building; this local file is ignored by Git. Plain HTTP remains available
for unauthenticated health checks, but authenticated POST requests fail closed
over HTTP or when certificate verification fails.

This Kconfig option only enables firmware command reception. Backend dispatch
still requires the independent `DEVICE_COMMANDS_ENABLED` and
`DEVICE_REAL_COMMANDS_ENABLED` Development gates, the authenticated firmware
compatibility evidence, the registered capability, and recorded hardware
acceptance. Do not use a simulated Device or simulator ACK as physical acceptance.

## Verification boundary

Host relay tests cover the existing GPIO16 active-low driver. An ESP-IDF build
checks compilation of this component. Physical acceptance still requires a
bench test with the actual ESP32, broker ACLs and Backend, verifying ON/OFF,
correlated ACKs, reconnect resubscription, expiry rejection and uncertain ACK
delivery. Keep the relay contacts disconnected from any equipment during the
initial electrical verification.
