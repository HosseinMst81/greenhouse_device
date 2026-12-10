# Greenhouse Wi-Fi component

This component owns the ESP-IDF station interface, its configuration, Wi-Fi/IP
event handling, scanning, and connection state. Application code should use only
the public API in `include/greenhouse_wifi.h`.

## Configuration

Set `GREENHOUSE_WIFI_SSID` and `GREENHOUSE_WIFI_PASSWORD` in `idf.py menuconfig`
under **Greenhouse Wi-Fi Configuration**. Set the SSID and password locally for
your network; the component does not embed personal network credentials in its
source files. An empty password is accepted only for an intentionally open
network. Passwords are never written to the log.

The component validates the SSID (1-32 bytes) and password (empty, 8-63 bytes,
or a 64-character hexadecimal PSK) before touching the Wi-Fi driver.

## Lifecycle

Call the API in this order:

1. `greenhouse_wifi_init()` initializes NVS, netif, the default event loop,
   station interface, synchronization, event handlers, and the Wi-Fi driver;
   it applies the validated station configuration but does not start the driver.
2. `greenhouse_wifi_start()` starts the driver.
3. `greenhouse_wifi_scan()` optionally performs a blocking scan and logs results.
4. `greenhouse_wifi_connect()` begins one connection attempt and returns without
   waiting for DHCP.
5. `greenhouse_wifi_wait_for_connection(timeout_ms)` waits for
   `IP_EVENT_STA_GOT_IP`. Pass `UINT32_MAX` to wait indefinitely.

Use `greenhouse_wifi_is_connected()` to query IP-level connectivity.
`greenhouse_wifi_disconnect()` and `greenhouse_wifi_stop()` explicitly disconnect
the station and stop the driver. After a later disconnect event, the component
clears its connected state; the application may request another connection.

The station configuration enables ESP-IDF's bounded `failure_retry_cnt` for
initial association. The component does not run an autonomous reconnect loop.

## Notes

The component returns ESP-IDF errors to its caller and does not abort with
`ESP_ERROR_CHECK()`. The application may choose to treat initialization or
connectivity failures as fatal. NVS recovery erases NVS only when ESP-IDF reports
that the partition has no free pages or contains an incompatible version.
