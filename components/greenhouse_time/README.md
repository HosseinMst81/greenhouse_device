# Greenhouse time component

Synchronizes the system clock through ESP-NETIF SNTP after Wi-Fi has obtained
an IP address. If the initial attempt fails, a background task retries until
synchronization succeeds. Retry delays start at 5 seconds, double after each
failure, and cap at 5 minutes. The task publishes trusted UTC to telemetry in
the same boot as soon as SNTP succeeds; the trust flag is reset after reboot.
Telemetry must not use a plausible-looking but unsynchronized system clock.

Telemetry timestamps are formatted in UTC as ISO 8601 and are not generated
when the clock is unset. Configure the server and wait timeout under
**Greenhouse Time Configuration** in `idf.py menuconfig`.
