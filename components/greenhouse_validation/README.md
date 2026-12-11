# Greenhouse validation component

This component builds and publishes the version-1 `connectivity_check` message
to `devices/{deviceId}/validation` at QoS 1. The body contains only `version`,
`event`, and `reportedAt`; the Device ID is supplied by the MQTT identity and
topic.

After the broker PUBACK, the component waits for the Backend to invalidate the
validation-only session. It then reconnects with the same Device ID and API key
using the MQTT component's bounded exponential backoff and jitter. The PUBACK
is not treated as proof of Backend activation. Operational authorization is
checked when telemetry subscribes to the ACK topic and publishes its batch.
