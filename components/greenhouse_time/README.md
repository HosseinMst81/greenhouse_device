# Greenhouse time component

Synchronizes the system clock through ESP-NETIF SNTP after Wi-Fi has obtained
an IP address. It queries the configured primary server and two configured
fallback servers. If none replies, a background task retries until
synchronization succeeds. Retry delays start at 5 seconds, double after each
failure, and cap at 5 minutes. The task publishes trusted UTC to telemetry in
the same boot as soon as SNTP succeeds; the trust flag is reset after reboot.
Telemetry must not use a plausible-looking but unsynchronized system clock.

Telemetry timestamps are formatted in UTC as ISO 8601 and are not generated
when the clock is unset. Configure the primary server, both fallbacks and wait
timeout under **Greenhouse Time Configuration** in `idf.py menuconfig`. The
network must permit outbound UDP port 123 and return traffic; server failover
cannot bypass a hotspot or firewall that blocks NTP for every server.
