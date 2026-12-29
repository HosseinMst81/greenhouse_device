# Device provisioning and commissioning

This guide describes the current firmware startup and the Backend contract it
uses. Provisioning itself is performed by the Backend/device-management
workflow; this repository does not create Device identities or API keys.

## Required values from the Backend

Before configuring firmware, obtain these values for the same target
environment:

- Provisioned Device UUID.
- Newly issued raw Device API key.
- MQTT broker hostname and port.
- Broker CA chain if the broker uses a private certificate authority.
- Backend base URL for the optional HTTP health check.

The Device UUID is used as both MQTT client ID and username. The raw Device API
key is used as the MQTT password. The firmware validates that the Device ID is
UUID-shaped and that the API key and broker hostname are present. It never logs
the credential values.

The local EMQX broker uses a private Root CA. Its public trust anchor is tracked
at `components/greenhouse_mqtt/certs/broker_ca.pem` and is embedded in firmware.
The corresponding CA private key is kept outside this repository on the host and
must never be copied to a device or committed. Confirm the CA fingerprint with
the broker deployment before building or commissioning devices.

## Local configuration

Run `idf.py menuconfig` and configure:

| Menu | Setting | Notes |
| --- | --- | --- |
| Greenhouse Wi-Fi | SSID / Password | Use a reachable 2.4 GHz network. |
| Greenhouse MQTT | Provisioned Device ID | Device UUID from provisioning. |
| Greenhouse MQTT | Newly provisioned Device API key | Raw API key from the same provisioning operation. |
| Greenhouse MQTT | Broker hostname / port | Target environment endpoint; default port is 8883. |
| Greenhouse MQTT | TLS with certificate verification | Enabled by default; keep enabled for normal deployments. |
| Greenhouse MQTT | Keepalive / connect timeout | Defaults are 60 seconds / 20 seconds. |
| Greenhouse MQTT | Reconnect attempts and delay | Defaults are 5 attempts, 1 second base and 16 second maximum. |
| Greenhouse MQTT | Run commissioning validation | Disabled by default; enable only while installing a validation-only credential. Already active operational Device credentials must skip this exchange. |
| Greenhouse Time | SNTP server / timeout | Defaults are `pool.ntp.org` / 30 seconds. |
| Greenhouse HTTP | Backend base URL | Used only for `GET /livez`; local development uses `http://MCBs-MacBook-Pro.local:3001`, resolved through mDNS. |
| Greenhouse Telemetry | ACK timeout | Default 60 seconds. |
| Greenhouse Telemetry | Retry base / maximum | Defaults are 5 / 60 seconds. |
| Greenhouse Telemetry | Queue high-water threshold | Default 240 records (300-record slot capacity). |
| Greenhouse Telemetry | Sampling interval | Default 60 seconds; set to 15 seconds for connected stress testing. |
| Greenhouse Telemetry | Environmental sensor provider | Safe default is no provider; synthetic is development-only; physical selects the AM2301/DHT21 temperature/humidity driver. |
| Greenhouse Telemetry | AM2301 DATA GPIO | Defaults to GPIO4 for the current D4 wiring; confirm the board-specific D4 pinout. |

The Device ID and API key are intentionally blank in `sdkconfig.defaults`.
Local `sdkconfig` is Git-ignored. Never commit or share it, config dumps, or
serial logs that may contain environment details. The public broker Root CA at
`components/greenhouse_mqtt/certs/broker_ca.pem` is embedded in firmware; the
Root CA private key is not present in this repository. TLS certificate and
broker IP identity verification must remain enabled.

The broker server certificate must also identify the configured broker
hostname or IP address in its Subject Alternative Name (SAN). When the device
connects to an IP address, the certificate needs a matching `iPAddress` SAN.
Trusting the issuing CA verifies the certificate chain; ESP-TLS separately
checks the broker identity. Both checks must pass. Do not disable hostname
matching to accommodate a certificate that lacks the required SAN.

## Startup and commissioning sequence

`main/main.c` performs these steps:

1. Validate local Device identity and MQTT endpoint configuration.
2. Initialize and start Wi-Fi, scan, connect, and wait up to 30 seconds for an
   IP address. The station retries after disconnect events so a temporarily
   unavailable access point can recover without rebooting. Reason 201 means
   `WIFI_REASON_NO_AP_FOUND`; check that the configured SSID is visible on
   2.4 GHz and that the hotspot has not changed band, SSID, or security mode.
   Wi-Fi unavailability is logged; persisted telemetry remains on flash.
3. Attempt SNTP synchronization. New samples and queued packet delivery require
   trusted UTC; if synchronization fails, the background retry task continues
   and sampling cycles are skipped until trusted time becomes available.
4. When both Wi-Fi and time are available, issue HTTP `GET /livez` as a
   diagnostic. A failed health check is logged and does not itself stop MQTT.
5. Initialize and start MQTT 3.1.1. TLS and certificate verification are on by
   default. The Device uses a persistent MQTT session (`cleanSession=false`);
   automatic client reconnect is disabled because the application controls
   bounded retries.
6. Only when `CONFIG_GREENHOUSE_MQTT_RUN_COMMISSIONING_VALIDATION` is enabled,
   and MQTT plus trusted UTC are available, publish the version-1 commissioning
   `connectivity_check` message to `devices/{deviceId}/validation` at QoS 1.
   This option is for a validation-only credential during initial installation.
   The Backend correctly denies that topic to an already active operational
   credential; normal development profiles therefore leave this option disabled.
   When enabled, wait for PUBACK and the expected Backend validation-session
   disconnect, then reconnect with the same Device identity.
7. Mount the `telemetry` flash partition through ESP-IDF Wear Levelling and
   recover the journal. A storage recovery error keeps the partition intact and
   pauses telemetry publishing/acquisition; Wi-Fi, SNTP and MQTT diagnostics
   remain active while recovery is retried. Do not erase the partition to bypass
   a recovery error.
8. Start the durable telemetry delivery task. It reconnects when necessary,
   subscribes to `devices/{deviceId}/ack` at QoS 1, and requires a successful
   SUBACK before publishing telemetry.
9. Start periodic acquisition only when a sensor provider is configured. The
   production default selects no provider. The development profile explicitly
   selects the synthetic provider, whose bounded gradual values are labelled in
   logs and are not physical sensor evidence. The optional physical provider
   uses the AM2301/DHT21 on the configured DATA GPIO and produces only
   `temp_ambient_1` and `humidity_ambient_1`; CO₂ is not fabricated. Confirm the
   board's D4-to-GPIO4 mapping, 3.3 V supply, common ground and DATA pull-up.

The MQTT component owns transport lifecycle and QoS acknowledgements. The
validation component owns the commissioning message and expected session
transition. The telemetry component owns packet validation, persistent queue
state, retries, ACK correlation and terminal `DONE`/`DROP`/`EXPIRED` handling.

## Telemetry wire contract

Publish topic: `devices/{deviceId}/telemetry`, QoS 1.

```json
{
  "version": 2,
  "messageId": "550e8400-e29b-41d4-a716-446655440000",
  "recordedAt": "2026-12-11T00:00:00.000Z",
  "readings": [
    { "metric": "temp_ambient_1", "value": 24.5 },
    { "metric": "humidity_ambient_1", "value": 90.0 },
    { "metric": "co2_level", "value": 1200.0 }
  ]
}
```

The ACK topic is `devices/{deviceId}/ack`, QoS 1. The version-2 ACK envelope
contains `version`, `messageId`, `recordedAt`, and `outcome` (`DONE` or `DROP`).
Optional `reason` and `rejected` fields carry Backend rejection information.
Unknown keys, malformed rejection entries, unsupported versions and invalid
UUIDs are rejected. The device accepts an ACK only when its `messageId` exactly
matches the persisted in-flight packet on the device-specific topic. The
timestamp is validated but never used as an identity.

Every new batch gets a new UUIDv4 before it is persisted. All retries preserve
the original packet bytes, including `messageId`, timestamp and readings. The
journal format is v3; existing v2 journal banks fail closed and must be drained
with the previous firmware or preserved for controlled review before a firmware
upgrade. See the [Backend Protocol v2 contract](https://github.com/HosseinMst81/Smart-Greenhouse-Platform-/blob/integration/backend/doc/Telemetry-Protocol-v2.md).

A broker PUBACK confirms broker receipt only. The firmware waits for the
matching application-level `DONE` or `DROP` before committing a terminal queue
state. `DONE` completes the record; `DROP` retires it with only its bounded
reason code retained. Both are reclaimable during journal compaction. The device
also commits `EXPIRED` when the persisted sample-based 24-hour deadline passes.

## Build and flash

With ESP-IDF 6.1.1 activated, select either development profile without changing
source code. The helper copies the existing local `sdkconfig` (preserving the
current provisioned Device identity, key and Wi-Fi configuration) into a
profile-specific ignored config, explicitly enables synthetic measurements,
sets the interval, reconfigures and builds. The generated profile configs must
never be committed or shared.

```bash
scripts/configure-telemetry-profile.sh 15
grep -E '^CONFIG_GREENHOUSE_TELEMETRY_(ENABLE_SIMULATED_SENSORS|SAMPLE_INTERVAL_SECONDS)=' sdkconfig.dev-15s
idf.py -B build-dev-15s -p /dev/cu.usbserial-XXXX flash monitor

scripts/configure-telemetry-profile.sh 60
grep -E '^CONFIG_GREENHOUSE_TELEMETRY_(ENABLE_SIMULATED_SENSORS|SAMPLE_INTERVAL_SECONDS)=' sdkconfig.dev-60s
idf.py -B build-dev-60s -p /dev/cu.usbserial-XXXX flash monitor

tests/host/run.sh
```

Each profile build verifies the generated `sdkconfig`, the build's
`config/sdkconfig.h`, and an interval marker embedded in the actual ELF. The
firmware also logs its effective interval at startup. The normal production
`sdkconfig.defaults` remains 60 seconds with no sensor provider selected.

Replace the serial port with the one reported by the host. The custom 4 MiB
partition layout is in `partitions.csv`; it includes a dedicated 2.4375 MiB
telemetry partition. Changing the partition table or erasing flash can destroy
queued telemetry. Do not use `idf.py erase-flash` on a device whose pending data
must be preserved.

## Verification limits

Host tests validate protocol construction/parsing, lifecycle rules, journal
persistence, recovery after simulated interrupted writes, capacity and
compaction. They do not prove that the actual ESP32 flash, network, broker,
Backend worker or physical board behaves correctly. After a successful
commissioning run with real sensor acquisition enabled, verify the records in
Backend telemetry history. The AM2301 driver and decoder are implemented, but
physical accuracy/electrical acceptance and power-loss testing remain required.
