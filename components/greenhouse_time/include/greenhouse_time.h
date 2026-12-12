#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/** Synchronize the system clock with the configured SNTP server. */
esp_err_t greenhouse_time_sync_utc(void);

/** Start a current-boot background retry task after the initial sync attempt fails. */
esp_err_t greenhouse_time_start_sync_retry_task(void);

/** Format the synchronized system clock as a UTC ISO-8601 timestamp. */
esp_err_t greenhouse_time_get_utc_timestamp(char *timestamp, size_t timestamp_size);

/** Return trusted synchronized UTC epoch milliseconds; invalid after reboot until SNTP succeeds. */
esp_err_t greenhouse_time_get_trusted_utc_milliseconds(uint64_t *milliseconds);

/** Convert a validated canonical UTC timestamp to epoch milliseconds. */
esp_err_t greenhouse_time_utc_timestamp_to_epoch_milliseconds(
    const char *timestamp, uint64_t *milliseconds);

/** Validate an epoch-millisecond clock reading against the current-boot SNTP trust flag. */
bool greenhouse_time_utc_epoch_is_trusted(bool synchronized, uint64_t milliseconds);

typedef esp_err_t (*greenhouse_time_sync_attempt_fn)(void *context);
typedef void (*greenhouse_time_retry_delay_fn)(uint32_t delay_ms, void *context);

/** Retry synchronization until it succeeds, using a bounded exponential delay. */
void greenhouse_time_retry_until_synced(greenhouse_time_sync_attempt_fn attempt,
                                         greenhouse_time_retry_delay_fn delay,
                                         void *context);

/** Validate the exact YYYY-MM-DDTHH:MM:SS.mmmZ UTC timestamp form. */
bool greenhouse_time_is_valid_utc_timestamp(const char *timestamp);
