#include "greenhouse_validation.h"

#include <stdio.h>

#include "greenhouse_time.h"

esp_err_t greenhouse_validation_build_message(const char *reported_at,
                                              char *payload, size_t payload_size)
{
    if (!greenhouse_time_is_valid_utc_timestamp(reported_at) ||
        payload == NULL || payload_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const int length = snprintf(payload, payload_size,
                                "{\"version\":1,\"event\":\"connectivity_check\",\"reportedAt\":\"%s\"}",
                                reported_at);
    if (length < 0 || (size_t)length >= payload_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}
