#pragma once

#include <stdbool.h>

#include "esp_err.h"

/** Initialize the optional output in its logical OFF state. */
esp_err_t greenhouse_gpio_output_init(void);

/** Set a deterministic logical output state after successful initialization. */
esp_err_t greenhouse_gpio_output_set(bool enabled);
