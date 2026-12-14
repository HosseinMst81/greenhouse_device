#include "greenhouse_sampling.h"

#include <math.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "greenhouse_sampling_schedule.h"
#include "greenhouse_sensor_provider.h"
#include "greenhouse_telemetry.h"
#include "greenhouse_time.h"

static const char *TAG = "GREENHOUSE_SAMPLING";
#define GREENHOUSE_STRINGIFY_INNER(value) #value
#define GREENHOUSE_STRINGIFY(value) GREENHOUSE_STRINGIFY_INNER(value)
static const char s_sampling_interval_marker[] =
    "sampling_interval_seconds=" GREENHOUSE_STRINGIFY(
        CONFIG_GREENHOUSE_TELEMETRY_SAMPLE_INTERVAL_SECONDS);
static TaskHandle_t s_sampling_task;

static double reading_value(const greenhouse_sensor_batch_t *batch, const char *metric)
{
    for (size_t index = 0; index < batch->count && index < 3; ++index) {
        if (batch->readings[index].metric != NULL &&
            strcmp(batch->readings[index].metric, metric) == 0) {
            return batch->readings[index].value;
        }
    }
    return NAN;
}

static void sampling_task(void *argument)
{
    const greenhouse_sensor_provider_t *provider = argument;
    const TickType_t interval = pdMS_TO_TICKS(
        CONFIG_GREENHOUSE_TELEMETRY_SAMPLE_INTERVAL_SECONDS * 1000U);
    TickType_t cycle_anchor = xTaskGetTickCount();

    if (provider->simulated) {
        ESP_LOGW(TAG, "Synthetic provider=%s enabled; values are not physical sensor readings",
                 provider->name);
    } else {
        ESP_LOGI(TAG, "Physical sensor provider=%s started", provider->name);
    }
    uint32_t cycle_number = 0;
    for (;;) {
        /* The first acquisition also observes the configured period. */
        vTaskDelayUntil(&cycle_anchor, interval);
        cycle_number++;
        uint64_t trusted_utc = 0;
        char recorded_at[25];
        greenhouse_sensor_batch_t batch = {0};
        esp_err_t error = greenhouse_time_get_trusted_utc_milliseconds(&trusted_utc);
        if (error == ESP_OK) error = provider->read_batch(provider->context, &batch);
        /* Timestamp the completed acquisition, not task startup or MQTT send. */
        if (error == ESP_OK) error = greenhouse_time_get_trusted_utc_milliseconds(&trusted_utc);
        if (error == ESP_OK) error = greenhouse_time_get_utc_timestamp(recorded_at, sizeof(recorded_at));

        if (error != ESP_OK) {
            ESP_LOGW(TAG, "Acquisition cycle=%u skipped: provider or trusted UTC unavailable (%s)",
                     (unsigned int)cycle_number, esp_err_to_name(error));
        } else {
            const bool valid = greenhouse_sensor_batch_is_complete_and_valid(&batch);
            ESP_LOGI(TAG,
                     "Acquisition cycle=%u recordedAt=%s temp_ambient_1=%.2fC humidity_ambient_1=%.2f%% co2_level=%.0fppm validation=%s",
                     (unsigned int)cycle_number, recorded_at,
                     reading_value(&batch, "temp_ambient_1"),
                     reading_value(&batch, "humidity_ambient_1"),
                     reading_value(&batch, "co2_level"), valid ? "PASS" : "FAIL");
            if (!valid) {
                ESP_LOGW(TAG, "Acquisition cycle=%u skipped: required sensor batch is incomplete, stale, invalid or non-finite",
                         (unsigned int)cycle_number);
            } else {
                greenhouse_telemetry_reading_t readings[3];
                for (size_t index = 0; index < 3; ++index) {
                    readings[index] = (greenhouse_telemetry_reading_t){
                        .metric = batch.readings[index].metric,
                        .value = batch.readings[index].value,
                    };
                }
                char message_id[37] = {0};
                uint64_t record_id = 0;
                error = greenhouse_telemetry_submit_batch(recorded_at, readings, 3,
                                                           message_id, &record_id);
                if (error == ESP_OK) {
                    ESP_LOGI(TAG, "Acquisition cycle=%u durably persisted: provider=%s record_id=%llu messageId=%s",
                             (unsigned int)cycle_number, provider->name,
                             (unsigned long long)record_id, message_id);
                } else {
                    ESP_LOGE(TAG, "Acquisition cycle=%u was not durably accepted: %s (0x%x)",
                             (unsigned int)cycle_number, esp_err_to_name(error),
                             (unsigned int)error);
                }
            }
        }

        const TickType_t now = xTaskGetTickCount();
        cycle_anchor = greenhouse_sampling_advance_anchor(cycle_anchor, now, interval);
    }
}

esp_err_t greenhouse_sampling_start(void)
{
    if (s_sampling_task != NULL) return ESP_OK;
    const greenhouse_sensor_provider_t *provider = greenhouse_sensor_provider_get();
    if (provider == NULL) {
#if CONFIG_GREENHOUSE_SENSOR_PROVIDER_PHYSICAL
        ESP_LOGW(TAG, "Physical sensor provider selected but not implemented; periodic acquisition remains disabled");
#else
        ESP_LOGW(TAG, "No sensor provider configured; periodic acquisition remains disabled");
#endif
        return ESP_OK;
    }
    if (xTaskCreate(sampling_task, "telemetry_sample", 4096, (void *)provider,
                    4, &s_sampling_task) != pdPASS) {
        s_sampling_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "Periodic acquisition task started: interval=%u seconds",
             (unsigned int)CONFIG_GREENHOUSE_TELEMETRY_SAMPLE_INTERVAL_SECONDS);
    ESP_LOGI(TAG, "Compiled sampling profile marker: %s", s_sampling_interval_marker);
    return ESP_OK;
}
