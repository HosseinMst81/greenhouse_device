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
- **Require TLS with broker certificate verification**: leave enabled when
  the broker uses TLS. The ESP-IDF trusted certificate bundle is used by
  default; certificate verification is never bypassed.
- Keepalive, connection timeout, and bounded reconnect values as required by
  the deployment.

For a broker using a private CA, place its PEM root/intermediate chain at
`components/greenhouse_mqtt/certs/broker_ca.pem`. That local file is Git-ignored
and embedded into the firmware at build time. Do not commit broker credentials
or environment-specific trust material.

The Device ID and API key are passed as MQTT client ID/username and raw password,
respectively. The component never logs those values. Missing identity or broker
configuration is rejected before Wi-Fi or MQTT authentication begins.

TLS requires a valid UTC clock. `greenhouse_time` must synchronize SNTP before
this component starts a TLS connection.
