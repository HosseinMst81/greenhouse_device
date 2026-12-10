# Greenhouse time component

Synchronizes the system clock through ESP-NETIF SNTP after Wi-Fi has obtained
an IP address. Telemetry timestamps are formatted in UTC as ISO 8601 and are
not generated when the clock is unset. Configure the server and wait timeout
under **Greenhouse Time Configuration** in `idf.py menuconfig`.
