#include "greenhouse_time.h"

#define GREENHOUSE_TIME_RETRY_BASE_MS UINT32_C(5000)
#define GREENHOUSE_TIME_RETRY_MAX_MS UINT32_C(300000)

void greenhouse_time_retry_until_synced(greenhouse_time_sync_attempt_fn attempt,
                                         greenhouse_time_retry_delay_fn delay,
                                         void *context)
{
    if (attempt == NULL || delay == NULL) return;

    uint32_t retry_delay_ms = GREENHOUSE_TIME_RETRY_BASE_MS;
    for (;;) {
        delay(retry_delay_ms, context);
        if (attempt(context) == ESP_OK) return;
        if (retry_delay_ms < GREENHOUSE_TIME_RETRY_MAX_MS / 2U) {
            retry_delay_ms *= 2U;
        } else {
            retry_delay_ms = GREENHOUSE_TIME_RETRY_MAX_MS;
        }
    }
}
