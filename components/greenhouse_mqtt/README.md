# Greenhouse MQTT component

This component owns the generic ESP-MQTT client, session lifecycle, QoS publish
and subscribe operations, PUBACK/SUBACK handling, incoming message assembly,
and bounded manual reconnection. It does not construct Device-specific topics
or business payloads.

## Local configuration

Run `idf.py menuconfig` and open **Greenhouse MQTT Configuration**. Set:

- **Provisioned Device ID (UUID)**: Device ID returned by Backend provisioning.
- **Newly provisioned Device API key**: raw Device API key returned by the
  current provisioning operation. This uses a new Kconfig key so an older
  local credential setting is never reused accidentally.
- **MQTT broker hostname or IP address** and **MQTT broker port**: endpoint for
  the target Backend environment.
- For local development, use the Mac's Bonjour name ending in `.local`. The
  firmware resolves it with mDNS before connecting and refreshes the address on
  reconnect; it does not persist the DHCP address in firmware settings.
- **Require TLS with broker certificate verification**: leave enabled when
  the broker uses TLS. This deployment embeds its dedicated private Root CA;
  certificate-chain verification is never bypassed.
- **Broker hostname identity**: the configured hostname or IP address must
  appear in the broker server certificate's Subject Alternative Name (SAN).
  ESP-TLS hostname matching remains enabled; a private CA trust anchor does
  not replace this identity check.
- Keepalive, connection timeout, and bounded reconnect values as required by
  the deployment.

For the local Smart Greenhouse EMQX environment, the public Root CA certificate
is tracked at `components/greenhouse_mqtt/certs/broker_ca.pem`. CMake embeds this
certificate and the MQTT client uses it as its dedicated trust anchor instead
of the public certificate bundle. The matching Root CA private key is stored
outside the repository in the host's protected SmartGreenhouse PKI directory;
it is never copied into firmware or committed. The active Root CA SHA-256
fingerprint is `95:82:98:D3:C5:EB:4D:01:92:6F:06:EE:6B:CD:4D:91:49:F5:6F:B3:50:00:BF:E1:A9:C6:F9:03:3F:9B:7F:EB`.
The public certificate is safe to distribute with firmware, but never commit
broker credentials or private keys. Verify the Root CA fingerprint against the
deployment before release.

The server certificate must be valid for the exact value configured as
**MQTT broker hostname or IP address**. For an IP endpoint, issue a certificate
with an `iPAddress` SAN; for a `.local` endpoint, issue a certificate with a DNS
SAN for that hostname. The MQTT transport resolves the name to an IP address but
passes the configured hostname separately for certificate identity checking.
A Common Name such as `Server` is not a substitute. Do not set MQTT
`skip_cert_common_name_check` or ESP-TLS `skip_common_name` to true to work around
a certificate mismatch.

The Device ID and API key are passed as MQTT client ID/username and raw password,
respectively. The component never logs those values. Missing identity or broker
configuration is rejected before Wi-Fi or MQTT authentication begins.

TLS requires a valid UTC clock. `greenhouse_time` must synchronize SNTP before
this component starts a TLS connection.
