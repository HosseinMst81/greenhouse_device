# Greenhouse HTTP component

This component provides bounded HTTP requests to the configured Backend base
URL. The current application uses `greenhouse_http_get("/livez")` as a startup
health diagnostic when Wi-Fi and UTC time are available. Normal telemetry is
sent through MQTT; this component does not publish telemetry batches.

Configure **Backend base URL** and **HTTP request timeout** under **Greenhouse
HTTP Configuration** in `idf.py menuconfig`. The base URL must not end in `/`,
and request paths must begin with `/`.

The health-check result is diagnostic. A failed `/livez` request is logged but
does not by itself stop the MQTT telemetry service from starting.
