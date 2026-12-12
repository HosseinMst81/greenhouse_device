#include "greenhouse_telemetry_delivery_policy.h"

esp_err_t greenhouse_telemetry_prepare_delivery_cycle(
    greenhouse_telemetry_get_time_fn get_time,
    greenhouse_telemetry_expire_fn expire,
    greenhouse_telemetry_mqtt_ready_fn mqtt_ready,
    size_t *expired_count)
{
    if (get_time == NULL || expire == NULL || mqtt_ready == NULL || expired_count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *expired_count = 0;
    uint64_t now_utc_milliseconds = 0;
    esp_err_t error = get_time(&now_utc_milliseconds);
    if (error != ESP_OK) return error;

    error = expire(now_utc_milliseconds, expired_count);
    if (error != ESP_OK || *expired_count > 0) return error;

    return mqtt_ready();
}
