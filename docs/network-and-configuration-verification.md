# Network, port and firmware configuration verification

Use this checklist when commissioning the ESP32 against the local development
Backend. It verifies the host, Docker port publication, firmware build settings
and the table actually stored on the ESP32. Keep credentials private; the
commands below deliberately avoid printing the Device API key or Wi-Fi password.

## Current development endpoint

The checked local configuration currently uses:

| Service | Firmware setting | Host listener / container mapping |
| --- | --- | --- |
| Backend health | `CONFIG_GREENHOUSE_HTTP_BASE_URL=http://MCBs-MacBook-Pro.local:3001` | Host TCP `3001` |
| MQTT over TLS | `CONFIG_GREENHOUSE_MQTT_BROKER_HOST=MCBs-MacBook-Pro.local`, port `8883` | EMQX TCP `8883:8883` |
| MQTT plain TCP | Not used by firmware | EMQX TCP `1883:1883` (diagnostic only) |
| EMQX Dashboard | Not used by firmware | Host TCP `18083:18083` |
| SNTP | `pool.ntp.org`, `time.google.com`, `time.cloudflare.com` | Outbound UDP `123` and DNS |

The firmware uses the Mac's Bonjour hostname rather than a DHCP address. The
Wi-Fi component resolves the `.local` name with an explicit mDNS A-record query
after acquiring an IP address. HTTP requests use the resolved IPv4 address, and
MQTT uses that address for transport while retaining the original hostname for
TLS identity verification. MQTT reconnect attempts repeat the mDNS lookup, so a
changed DHCP address is picked up without reflashing. The broker certificate
contains the DNS SAN `MCBs-MacBook-Pro.local`; the same Root CA remains pinned in
firmware. mDNS requires the ESP32 and Mac to share a LAN that forwards multicast
DNS traffic; guest Wi-Fi/client isolation must be disabled.

## Local Backend processes required for terminal ACKs

The HTTP API, measurement worker and MQTT adapter are separate processes in the
local development environment. A successful `/livez` response proves only that
the HTTP process is alive. The API and worker can be running while the MQTT
gateway session is disconnected; in that state the ESP32 can receive broker
PUBACKs but no Backend terminal ACKs.

Start all three Backend processes from `backend/`:

```bash
npm run dev
npm run worker
npm run dev:mqtt-adapter
```

Before testing telemetry delivery, require `GET /readyz` to return HTTP 200 and
confirm that EMQX lists `smart-greenhouse-gateway` as connected with subscriptions
to `devices/+/telemetry` and `devices/+/validation`. The device itself must also
receive QoS 1 SUBACK for `devices/{deviceId}/ack`. Keep the MQTT adapter running
through the hardware test; restarting it later can resume a persistent session
and drain messages queued while it was disconnected.

## 1. Activate the matching ESP-IDF environment

Open a clean terminal (leave any unrelated `(venv)` activated by another
project), then run:

```bash
source "$HOME/.espressif/v6.1.1/esp-idf/export.sh"
idf.py --version
python --version
echo "$IDF_PATH"
echo "$IDF_PYTHON_ENV_PATH"
```

Expected: ESP-IDF `v6.1.1`, `IDF_PATH` ending in
`/.espressif/v6.1.1/esp-idf`, and `IDF_PYTHON_ENV_PATH` ending in
`/.espressif/python_env/idf6.1_py3.14_env`. The older generated
`~/.espressif/tools/activate_idf_v6.1.1.sh` on this host still activates
`~/.espressif/tools/python/v6.1.1/venv`; that is the source of the interpreter
warning in the reported terminal output. Use the framework's `export.sh`.
If an existing `build/` directory was configured with the old interpreter,
ESP-IDF will reject that CMake cache after switching environments. Preserve it
and configure a fresh build directory, for example:

```bash
idf.py -B /tmp/greenhouse-device-build-verify build
```

## 2. Verify the host address and published ports

```bash
ipconfig getifaddr en0
lsof -nP -iTCP:3001 -sTCP:LISTEN
lsof -nP -iTCP:8883 -sTCP:LISTEN
docker ps --format 'table {{.Names}}\t{{.Status}}\t{{.Ports}}'
docker inspect greenhouse-emqx --format '{{json .NetworkSettings.Ports}} {{.State.Health.Status}}'
curl -fsS http://127.0.0.1:3001/livez
nc -vz 127.0.0.1 8883
```

The configured broker host and HTTP host must be reachable from the Wi-Fi
network used by the ESP32. The local `.local` hostname is resolved by the
firmware through mDNS and refreshed on MQTT reconnect, so DHCP address changes
do not require menuconfig edits or reflashing. The ESP32 and Mac must share a
LAN that forwards mDNS multicast traffic. `127.0.0.1` is only a host-side test
address. Docker must publish the broker's container port `8883` to host port
`8883`; an `EXPOSE` declaration alone is not enough.

Verify the broker's CA chain from the host:

```bash
openssl s_client -connect 127.0.0.1:8883 \
  -servername MCBs-MacBook-Pro.local \
  -CAfile components/greenhouse_mqtt/certs/broker_ca.pem \
  -verify_return_error -verify 4 </dev/null
```

Require `Verify return code: 0 (ok)`. The ESP32 also checks that the broker
certificate SAN matches the configured IP/hostname. Keep that identity check
enabled; a valid CA chain alone does not prove the endpoint identity.

## 3. Verify the active firmware configuration and partition table

From the firmware repository root:

```bash
grep -E '^(CONFIG_IDF_TARGET=|CONFIG_ESPTOOLPY_FLASHSIZE=|CONFIG_PARTITION_TABLE_CUSTOM_FILENAME=|CONFIG_WL_SECTOR_SIZE=|CONFIG_WL_SECTOR_MODE=|CONFIG_GREENHOUSE_HTTP_BASE_URL=|CONFIG_GREENHOUSE_MQTT_BROKER_HOST=|CONFIG_GREENHOUSE_MQTT_BROKER_PORT=|CONFIG_GREENHOUSE_TIME_SNTP_SERVER=)' sdkconfig
idf.py -B /tmp/greenhouse-device-build-verify reconfigure
python "$IDF_PATH/components/partition_table/gen_esp32part.py" \
  --flash-size 4MB partitions.csv /tmp/greenhouse-partitions-expected.bin
python "$IDF_PATH/components/partition_table/gen_esp32part.py" \
  /tmp/greenhouse-partitions-expected.bin
python "$IDF_PATH/components/partition_table/gen_esp32part.py" \
  /tmp/greenhouse-device-build-verify/partition_table/partition-table.bin
```

The decoded expected and generated tables must agree with these fixed ranges:

| Name | Offset | Size |
| --- | ---: | ---: |
| `nvs` | `0x9000` | `0x6000` |
| `phy_init` | `0xF000` | `0x1000` |
| `factory` | `0x10000` | `0x180000` |
| `telemetry` | `0x190000` | `0x270000` |

The current journal uses Wear Levelling with 512-byte logical sectors in safe
mode (`CONFIG_WL_SECTOR_SIZE=512`, `CONFIG_WL_SECTOR_MODE=1`). Keep these settings
stable across firmware updates while the telemetry partition contains data.
Changing the Wear Levelling geometry changes how the same physical partition is
interpreted. The firmware now logs the partition offset/size and active logical
sector size at startup to make this visible.

## 4. Verify what is actually flashed

The build configuration proves what the next image will contain. Read the
partition table from the board to verify what is currently installed:

```bash
python -m esptool --chip esp32 --port /dev/cu.usbserial-210 \
  read-flash 0x8000 0x1000 /tmp/greenhouse-device-partition-table.bin
python "$IDF_PATH/components/partition_table/gen_esp32part.py" \
  /tmp/greenhouse-device-partition-table.bin
```

Compare that output with the table in section 3. The device boot log should also
report a 4 MiB flash and the same four partitions. The firmware now reports the
Wear Levelling sector size and telemetry partition geometry after mounting.

Before investigating journal corruption, make a read-only raw backup of the
entire telemetry partition:

```bash
python -m esptool --chip esp32 --port /dev/cu.usbserial-210 \
  read-flash 0x190000 0x270000 /tmp/greenhouse-telemetry-before-recovery.bin
shasum -a 256 /tmp/greenhouse-telemetry-before-recovery.bin
```

Keep this file private and safe. Do not erase, reformat, or overwrite the
`telemetry` partition as a troubleshooting step. A committed event with a bad
payload CRC cannot be reconstructed from the CRC; the partition image is needed
for offline diagnosis and any possible salvage of unaffected records.

## 5. Interpret the reported failure sequence

`WIFI_REASON_NO_AP_FOUND` is reason `201`. The scan in the supplied log did see
`POCO X5 Pro 5G` at strong signal, but association then failed. Check the phone
hotspot is still enabled, uses 2.4 GHz compatibility mode, and retains the exact
SSID/password. A scan result only proves that a beacon was visible; it does not
prove successful association or DHCP. The firmware now retries after disconnect
events so it can recover when the access point becomes available again.

The original `pool.ntp.org` DNS error and MQTT `Host is unreachable` were
downstream of the missing station IP. On the subsequent hardware run, Wi-Fi
associated with `POCO X5 Pro 5G` (2.4 GHz, channel 1, WPA2) and received DHCP
address `10.51.7.129`. The Backend health check returned HTTP 200 and the MQTT
TLS connection was accepted by EMQX. This verifies the configured host address,
HTTP port `3001`, MQTT TLS port `8883`, certificate trust and broker identity on
the actual ESP32.

SNTP DNS succeeded for all three configured servers. Hardware testing on
2026-12-26 showed intermittent UDP/123 behavior: one earlier boot received no
replies from any server within the 45-second window (all reachability registers
`0x00`), while two subsequent boots synchronized UTC successfully. The retry
task continues with bounded backoff whenever the initial attempt fails. This
confirms that DNS works and the remaining uncertainty is the ESP32's
phone-hotspot/upstream UDP/123 path. A Mac host NTP test through its VPN interface
does not prove that the hotspot forwards UDP/123. If repeated retries continue to
show zero reachability, use a Wi-Fi access point that permits outbound UDP port
`123`, or explicitly allow NTP traffic through the hotspot/firewall. Multiple
servers cannot overcome a network policy that blocks UDP/123 universally.

The journal CRC failure is independent of network connectivity. The repeated
event 647 signature identified one previously damaged committed record. The
recovery implementation now isolates a committed payload-CRC failure, continues
scanning later events, and commits a compacted bank containing intact live
records. Every new event is read back before its commit marker is written. The
affected packet cannot be reconstructed, but a single damaged packet no longer
blocks the rest of the queue. On the 2026-12-26 hardware retest, the flashed
firmware recovered 159 pending records without a journal recovery error. After
the local MQTT adapter was started, the Backend processed the queued packets and
published matching terminal `DONE` acknowledgments. The ESP32 committed their
retirement and drained the queue. The subsequent firmware build includes
duplicate-ACK suppression and was flashed to the board; on its first boot it
synchronized UTC, recovered `pending=0`, `completed=190`, received QoS 1 SUBACK,
and started periodic physical AM2301 acquisition. Its first new physical sample
(record `310`, message ID `9a587c72-b961-43c7-83b9-b20c0dc0b869`) was persisted,
published with broker PUBACK, and retired after a matching Backend `DONE` ACK.
No ACK handoff queue overflow was reported during this transaction.
