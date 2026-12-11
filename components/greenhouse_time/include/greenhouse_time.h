#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

/** Synchronize the system clock with the configured SNTP server. */
esp_err_t greenhouse_time_sync_utc(void);

/** Format the synchronized system clock as a UTC ISO-8601 timestamp. */
esp_err_t greenhouse_time_get_utc_timestamp(char *timestamp, size_t timestamp_size);

/** Validate the exact YYYY-MM-DDTHH:MM:SS.mmmZ UTC timestamp form. */
bool greenhouse_time_is_valid_utc_timestamp(const char *timestamp);
