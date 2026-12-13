#pragma once

#include "esp_err.h"

/** Start periodic acquisition when an explicitly configured provider is available. */
esp_err_t greenhouse_sampling_start(void);
