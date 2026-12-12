#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef esp_err_t (*greenhouse_telemetry_get_time_fn)(uint64_t *now_utc_milliseconds);
typedef esp_err_t (*greenhouse_telemetry_expire_fn)(uint64_t now_utc_milliseconds,
                                                     size_t *expired_count);
typedef esp_err_t (*greenhouse_telemetry_mqtt_ready_fn)(void);

/** Check trusted time and commit expiry before consulting MQTT readiness. */
esp_err_t greenhouse_telemetry_prepare_delivery_cycle(
    greenhouse_telemetry_get_time_fn get_time,
    greenhouse_telemetry_expire_fn expire,
    greenhouse_telemetry_mqtt_ready_fn mqtt_ready,
    size_t *expired_count);
