#pragma once

#include "esp_err.h"

/** Submit the three configured integration-test measurements sequentially. */
esp_err_t greenhouse_telemetry_send_test_measurements(void);
