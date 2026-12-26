#include "greenhouse_telemetry_queue.h"

#include <stdlib.h>

#include "esp_log.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "wear_levelling.h"

static const char *TAG = "GREENHOUSE_TELEMETRY_QUEUE";
static greenhouse_telemetry_journal_t s_journal;
static wl_handle_t s_wl_handle = WL_INVALID_HANDLE;
static SemaphoreHandle_t s_queue_mutex;

static esp_err_t storage_read(void *context, size_t offset, void *data, size_t length)
{
    return wl_read((wl_handle_t)(intptr_t)context, offset, data, length);
}

static esp_err_t storage_write(void *context, size_t offset, const void *data, size_t length)
{
    return wl_write((wl_handle_t)(intptr_t)context, offset, data, length);
}

static esp_err_t storage_erase(void *context, size_t offset, size_t length)
{
    return wl_erase_range((wl_handle_t)(intptr_t)context, offset, length);
}

esp_err_t greenhouse_telemetry_queue_init(void)
{
    if (s_journal.initialized) return ESP_OK;
    if (s_queue_mutex == NULL) {
        s_queue_mutex = xSemaphoreCreateMutex();
        if (s_queue_mutex == NULL) return ESP_ERR_NO_MEM;
    }
    const esp_partition_t *partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "telemetry");
    if (partition == NULL) {
        ESP_LOGE(TAG, "Dedicated telemetry partition was not found");
        return ESP_ERR_NOT_FOUND;
    }
    esp_err_t error = wl_mount(partition, &s_wl_handle);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Wear-levelling initialization failed: %s", esp_err_to_name(error));
        return error;
    }
    const size_t logical_sector_size = wl_sector_size(s_wl_handle);
    ESP_LOGI(TAG, "Telemetry storage geometry: partition_offset=0x%lx partition_size=0x%lx wear_levelled_size=0x%lx logical_sector=%u configured_sector=%u",
             (unsigned long)partition->address, (unsigned long)partition->size,
             (unsigned long)wl_size(s_wl_handle), (unsigned int)logical_sector_size,
             (unsigned int)CONFIG_WL_SECTOR_SIZE);
    if (logical_sector_size != CONFIG_WL_SECTOR_SIZE) {
        ESP_LOGE(TAG, "Wear-levelling sector size does not match this firmware configuration; preserving telemetry partition");
        (void)wl_unmount(s_wl_handle);
        s_wl_handle = WL_INVALID_HANDLE;
        return ESP_ERR_INVALID_STATE;
    }
    greenhouse_telemetry_journal_io_t io = {
        .context = (void *)(intptr_t)s_wl_handle,
        .size = wl_size(s_wl_handle),
        .sector_size = logical_sector_size,
        .read = storage_read,
        .write = storage_write,
        .erase = storage_erase,
    };
    error = greenhouse_telemetry_journal_init(&s_journal, &io);
    if (error != ESP_OK) {
        if (error == ESP_ERR_INVALID_STATE) {
            ESP_LOGE(TAG, "Telemetry journal format is unsupported or corrupt (v2 journals require an explicit drain/backup before v3); partition preserved");
        }
        ESP_LOGE(TAG, "Persistent telemetry journal recovery failed: %s; partition preserved",
                 esp_err_to_name(error));
        (void)wl_unmount(s_wl_handle);
        s_wl_handle = WL_INVALID_HANDLE;
        return error;
    }
    greenhouse_telemetry_queue_stats_t stats;
    (void)greenhouse_telemetry_journal_stats(&s_journal, &stats);
    ESP_LOGI(TAG, "Queue recovered: pending=%u dropped=%u expired=%u completed=%u free=%u/%u bytes",
             (unsigned int)stats.pending_count,
             (unsigned int)stats.dropped_count, (unsigned int)stats.expired_count,
             (unsigned int)stats.completed_count, (unsigned int)stats.free_bytes,
             (unsigned int)stats.capacity_bytes);
    if (stats.recovered_torn_tail) {
        ESP_LOGW(TAG, "Recovered committed queue records before an interrupted tail write; compaction will reclaim the damaged tail");
    }
    if (stats.recovered_corrupt_events > 0) {
        ESP_LOGW(TAG, "Recovered queue with %u corrupt journal event(s) isolated; intact records remain available",
                 (unsigned int)stats.recovered_corrupt_events);
    }
    greenhouse_telemetry_queue_record_t *records = calloc(
        GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS, sizeof(*records));
    size_t record_count = 0;
    if (records != NULL && greenhouse_telemetry_journal_list_records(&s_journal, records,
            GREENHOUSE_TELEMETRY_QUEUE_MAX_RECORDS, &record_count) == ESP_OK) {
        for (size_t index = 0; index < record_count; ++index) {
            if (records[index].state == GREENHOUSE_TELEMETRY_RECORD_DROPPED) {
                ESP_LOGW(TAG, "Dropped record recovered pending compaction: record_id=%llu recordedAt=%s reason=%s",
                         (unsigned long long)records[index].record_id,
                         records[index].recorded_at,
                         records[index].rejection_reason[0] == '\0'
                             ? "unspecified" : records[index].rejection_reason);
            }
        }
    }
    free(records);
    return ESP_OK;
}

esp_err_t greenhouse_telemetry_queue_enqueue(
    const char *message_id,
    const char *recorded_at,
    const char *payload,
    size_t payload_length,
    uint64_t *record_id)
{
    if (s_queue_mutex == NULL || !s_journal.initialized) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_queue_mutex, portMAX_DELAY);
    const esp_err_t error = greenhouse_telemetry_journal_enqueue(
        &s_journal, message_id, recorded_at, payload, payload_length, record_id);
    if (error == ESP_OK) {
        ESP_LOGI(TAG, "Record persisted: record_id=%llu bytes=%u",
                 (unsigned long long)*record_id, (unsigned int)payload_length);
        greenhouse_telemetry_queue_stats_t stats;
        if (greenhouse_telemetry_journal_stats(&s_journal, &stats) == ESP_OK &&
            stats.pending_count + stats.dropped_count +
                stats.expired_count >= CONFIG_GREENHOUSE_TELEMETRY_QUEUE_HIGH_WATER) {
            ESP_LOGW(TAG, "Queue high-water mark reached: pending=%u dropped=%u expired=%u",
                     (unsigned int)stats.pending_count, (unsigned int)stats.dropped_count,
                     (unsigned int)stats.expired_count);
        }
    } else if (error == ESP_ERR_NO_MEM) {
        ESP_LOGE(TAG, "Queue full; new telemetry batch rejected and pending records retained");
    } else {
        ESP_LOGE(TAG, "Queue persistence failed: %s; publish prevented", esp_err_to_name(error));
    }
    xSemaphoreGive(s_queue_mutex);
    return error;
}

esp_err_t greenhouse_telemetry_queue_read_payload(
    uint64_t record_id,
    char *payload,
    size_t payload_capacity,
    size_t *payload_length)
{
    if (s_queue_mutex == NULL || !s_journal.initialized) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_queue_mutex, portMAX_DELAY);
    const esp_err_t error = greenhouse_telemetry_journal_read_payload(
        &s_journal, record_id, payload, payload_capacity, payload_length);
    xSemaphoreGive(s_queue_mutex);
    return error;
}

esp_err_t greenhouse_telemetry_queue_transition(
    uint64_t record_id,
    greenhouse_telemetry_record_event_t event,
    const char *reason)
{
    if (s_queue_mutex == NULL || !s_journal.initialized) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_queue_mutex, portMAX_DELAY);
    const esp_err_t error = greenhouse_telemetry_journal_transition(
        &s_journal, record_id, event, reason);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Record state commit failed: record_id=%llu error=%s",
                 (unsigned long long)record_id, esp_err_to_name(error));
    }
    xSemaphoreGive(s_queue_mutex);
    return error;
}

esp_err_t greenhouse_telemetry_queue_transition_with_diagnostic(
    uint64_t record_id,
    greenhouse_telemetry_record_event_t event,
    const char *reason,
    const char *diagnostic)
{
    if (s_queue_mutex == NULL || !s_journal.initialized) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_queue_mutex, portMAX_DELAY);
    const esp_err_t error = greenhouse_telemetry_journal_transition_with_diagnostic(
        &s_journal, record_id, event, reason, diagnostic);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Record state commit failed: record_id=%llu error=%s",
                 (unsigned long long)record_id, esp_err_to_name(error));
    }
    xSemaphoreGive(s_queue_mutex);
    return error;
}

esp_err_t greenhouse_telemetry_queue_read_diagnostic(
    uint64_t record_id,
    char *diagnostic,
    size_t diagnostic_capacity,
    size_t *diagnostic_length)
{
    if (s_queue_mutex == NULL || !s_journal.initialized) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_queue_mutex, portMAX_DELAY);
    const esp_err_t error = greenhouse_telemetry_journal_read_diagnostic(
        &s_journal, record_id, diagnostic, diagnostic_capacity, diagnostic_length);
    xSemaphoreGive(s_queue_mutex);
    return error;
}

esp_err_t greenhouse_telemetry_queue_next_pending(greenhouse_telemetry_queue_record_t *record)
{
    if (s_queue_mutex == NULL || !s_journal.initialized) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_queue_mutex, portMAX_DELAY);
    const esp_err_t error = greenhouse_telemetry_journal_next_pending(&s_journal, record);
    xSemaphoreGive(s_queue_mutex);
    return error;
}

esp_err_t greenhouse_telemetry_queue_list_records(
    greenhouse_telemetry_queue_record_t *records,
    size_t capacity,
    size_t *record_count)
{
    if (s_queue_mutex == NULL || !s_journal.initialized) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_queue_mutex, portMAX_DELAY);
    const esp_err_t error = greenhouse_telemetry_journal_list_records(
        &s_journal, records, capacity, record_count);
    xSemaphoreGive(s_queue_mutex);
    return error;
}

esp_err_t greenhouse_telemetry_queue_stats(greenhouse_telemetry_queue_stats_t *stats)
{
    if (s_queue_mutex == NULL || !s_journal.initialized) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_queue_mutex, portMAX_DELAY);
    const esp_err_t error = greenhouse_telemetry_journal_stats(&s_journal, stats);
    xSemaphoreGive(s_queue_mutex);
    return error;
}

esp_err_t greenhouse_telemetry_queue_expire(uint64_t now_utc_milliseconds, size_t *expired_count)
{
    if (s_queue_mutex == NULL || !s_journal.initialized) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_queue_mutex, portMAX_DELAY);
    const esp_err_t error = greenhouse_telemetry_journal_expire(
        &s_journal, now_utc_milliseconds, expired_count);
    xSemaphoreGive(s_queue_mutex);
    return error;
}

