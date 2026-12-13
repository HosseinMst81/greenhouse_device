#include "greenhouse_sampling.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "greenhouse_sampling_schedule.h"
#include "greenhouse_sensor_provider.h"
#include "greenhouse_telemetry.h"
#include "greenhouse_time.h"

static const char *TAG = "GREENHOUSE_SAMPLING";
static TaskHandle_t s_sampling_task;

static void sampling_task(void *argument)
{
    const greenhouse_sensor_provider_t *provider = argument;
    const TickType_t interval = pdMS_TO_TICKS(
        CONFIG_GREENHOUSE_TELEMETRY_SAMPLE_INTERVAL_SECONDS * 1000U);
    TickType_t cycle_anchor = xTaskGetTickCount();

    if (provider->simulated) {
        ESP_LOGW(TAG, "Simulation provider=%s enabled; values are not physical sensor readings",
                 provider->name);
    } else {
        ESP_LOGI(TAG, "Physical sensor provider=%s started", provider->name);
    }
    for (;;) {
        uint64_t trusted_utc = 0;
        char recorded_at[25];
        greenhouse_sensor_batch_t batch = {0};
        esp_err_t error = greenhouse_time_get_trusted_utc_milliseconds(&trusted_utc);
        if (error == ESP_OK) error = greenhouse_time_get_utc_timestamp(recorded_at, sizeof(recorded_at));
        if (error == ESP_OK) error = provider->read_batch(provider->context, &batch);

        if (error != ESP_OK) {
            ESP_LOGW(TAG, "Sample skipped: provider or trusted UTC unavailable (%s)",
                     esp_err_to_name(error));
        } else if (!greenhouse_sensor_batch_is_complete_and_valid(&batch)) {
            ESP_LOGW(TAG, "Sample skipped: required sensor batch is incomplete, stale, invalid or non-finite");
        } else {
            greenhouse_telemetry_reading_t readings[3];
            for (size_t index = 0; index < 3; ++index) {
                readings[index] = (greenhouse_telemetry_reading_t){
                    .metric = batch.readings[index].metric,
                    .value = batch.readings[index].value,
                };
            }
            error = greenhouse_telemetry_submit_batch(recorded_at, readings, 3);
            if (error == ESP_OK) {
                ESP_LOGI(TAG, "Complete sample durably accepted: provider=%s recordedAt=%s",
                         provider->name, recorded_at);
            } else {
                ESP_LOGE(TAG, "Sample was not durably accepted: %s (0x%x)",
                         esp_err_to_name(error), (unsigned int)error);
            }
        }

        const TickType_t now = xTaskGetTickCount();
        cycle_anchor = greenhouse_sampling_advance_anchor(cycle_anchor, now, interval);
        vTaskDelayUntil(&cycle_anchor, interval);
    }
}

esp_err_t greenhouse_sampling_start(void)
{
    if (s_sampling_task != NULL) return ESP_OK;
    const greenhouse_sensor_provider_t *provider = greenhouse_sensor_provider_get();
    if (provider == NULL) {
        ESP_LOGW(TAG, "No sensor provider configured; periodic acquisition remains disabled");
        return ESP_OK;
    }
    if (xTaskCreate(sampling_task, "telemetry_sample", 4096, (void *)provider,
                    4, &s_sampling_task) != pdPASS) {
        s_sampling_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "Periodic acquisition task started: interval=%u seconds",
             (unsigned int)CONFIG_GREENHOUSE_TELEMETRY_SAMPLE_INTERVAL_SECONDS);
    return ESP_OK;
}
