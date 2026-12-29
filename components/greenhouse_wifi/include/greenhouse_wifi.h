
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "esp_err.h"

/** Initialize NVS, networking, event handling, the driver, and station config. */
esp_err_t greenhouse_wifi_init(void);

/** Start the initialized Wi-Fi driver. Does not initiate a connection. */
esp_err_t greenhouse_wifi_start(void);

/** Stop the Wi-Fi driver. */
esp_err_t greenhouse_wifi_stop(void);

/** Scan nearby access points. The scan is synchronous. */
esp_err_t greenhouse_wifi_scan(void);

/** Begin connecting with the validated station configuration. */
esp_err_t greenhouse_wifi_connect(void);

/** Disconnect the station from its access point. */
esp_err_t greenhouse_wifi_disconnect(void);

/** Return true only after the station has acquired an IP address. */
bool greenhouse_wifi_is_connected(void);

/** Wait for IP acquisition; UINT32_MAX waits indefinitely. */
esp_err_t greenhouse_wifi_wait_for_connection(uint32_t timeout_ms);

/** Resolve a Bonjour hostname ending in .local to its current IPv4 address. */
esp_err_t greenhouse_wifi_resolve_mdns_host(const char *hostname,
                                             uint32_t timeout_ms,
                                             char *ipv4_address,
                                             size_t address_size);
