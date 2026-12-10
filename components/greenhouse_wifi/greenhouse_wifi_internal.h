#pragma once

#include "esp_err.h"
#include "esp_wifi.h"

esp_err_t greenhouse_wifi_load_config(wifi_config_t *config);
