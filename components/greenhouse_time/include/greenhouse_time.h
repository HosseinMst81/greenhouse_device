#pragma once

#include "esp_err.h"

/** Synchronize the system clock with the configured SNTP server. */
esp_err_t greenhouse_time_sync_utc(void);
