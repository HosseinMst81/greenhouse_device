#pragma once

#include "esp_err.h"

/** Start the protocol-v1 Relay Channel 1 MQTT command processor when enabled. */
esp_err_t greenhouse_relay_command_start(void);
