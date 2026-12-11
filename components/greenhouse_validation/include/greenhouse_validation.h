#pragma once

#include <stddef.h>

#include "esp_err.h"

/** Build the version-1 validation message using a caller-supplied UTC timestamp. */
esp_err_t greenhouse_validation_build_message(const char *reported_at,
                                              char *payload, size_t payload_size);

/** Publish validation, await the expected session invalidation, then reconnect. */
esp_err_t greenhouse_validation_run(void);
