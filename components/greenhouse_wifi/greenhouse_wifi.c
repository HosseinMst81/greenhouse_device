#include "greenhouse_wifi.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "mdns.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "nvs_flash.h"

#include "greenhouse_wifi_internal.h"

#define WIFI_CONNECTED_BIT BIT0
#define WIFI_RECONNECT_ENABLED_BIT BIT1

static const char *TAG = "GREENHOUSE_WIFI";
static EventGroupHandle_t s_wifi_events;
static SemaphoreHandle_t s_operation_mutex;
static bool s_initialized;
static bool s_started;
static bool s_mdns_initialized;

static esp_err_t initialize_nvs(void)
{
    esp_err_t error = nvs_flash_init();
    if (error == ESP_ERR_NVS_NO_FREE_PAGES || error == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS requires an erase before initialization");
        error = nvs_flash_erase();
        if (error != ESP_OK) {
            ESP_LOGE(TAG, "NVS erase failed: %s", esp_err_to_name(error));
            return error;
        }
        error = nvs_flash_init();
    }

    if (error != ESP_OK) {
        ESP_LOGE(TAG, "NVS initialization failed: %s", esp_err_to_name(error));
    }
    return error;
}

static void wifi_event_handler(void *argument, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    (void)argument;

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        ESP_LOGI(TAG, "Station interface started");
        return;
    }

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *event = event_data;
        const int reason = event != NULL ? event->reason : -1;
        xEventGroupClearBits(s_wifi_events, WIFI_CONNECTED_BIT);
        if (reason == WIFI_REASON_NO_AP_FOUND) {
            ESP_LOGW(TAG, "Configured access point was not found (reason=%d); checking the configured 2.4 GHz SSID and retrying",
                     reason);
        } else {
            ESP_LOGW(TAG, "Station disconnected, reason=%d; reconnecting", reason);
        }
        /* ESP-IDF stops retrying after failure_retry_cnt. Keep retrying while
         * the application wants the station connected, including after a
         * temporarily unavailable phone hotspot returns. */
        if ((xEventGroupGetBits(s_wifi_events) & WIFI_RECONNECT_ENABLED_BIT) != 0) {
            const esp_err_t reconnect_error = esp_wifi_connect();
            if (reconnect_error != ESP_OK && reconnect_error != ESP_ERR_WIFI_CONN) {
                ESP_LOGW(TAG, "Wi-Fi reconnect request failed: %s (0x%x)",
                         esp_err_to_name(reconnect_error), (unsigned int)reconnect_error);
            }
        }
        return;
    }

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_CONNECTED) {
        ESP_LOGI(TAG, "Associated with access point; waiting for DHCP address");
        return;
    }

    if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = event_data;
        if (event != NULL) {
            ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));
            xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
        }
    }
}

static esp_err_t take_operation_mutex(void)
{
    if (s_operation_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return xSemaphoreTake(s_operation_mutex, portMAX_DELAY) == pdTRUE
               ? ESP_OK
               : ESP_FAIL;
}

static esp_err_t clear_scan_results(void)
{
    const esp_err_t error = esp_wifi_clear_ap_list();
    if (error != ESP_OK) {
        ESP_LOGW(TAG, "Clearing cached scan results failed: %s", esp_err_to_name(error));
    }
    return error;
}

esp_err_t greenhouse_wifi_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    ESP_LOGI(TAG, "Initializing Wi-Fi subsystem");

    wifi_config_t station_config = {0};
    esp_err_t error = greenhouse_wifi_load_config(&station_config);
    if (error != ESP_OK) {
        return error;
    }

    error = initialize_nvs();
    if (error != ESP_OK) {
        return error;
    }

    error = esp_netif_init();
    if (error != ESP_OK && error != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "Network interface initialization failed: %s", esp_err_to_name(error));
        return error;
    }

    error = esp_event_loop_create_default();
    if (error != ESP_OK && error != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "Default event loop creation failed: %s", esp_err_to_name(error));
        return error;
    }

    if (esp_netif_create_default_wifi_sta() == NULL) {
        ESP_LOGE(TAG, "Failed to create default Wi-Fi station interface");
        return ESP_FAIL;
    }

    s_wifi_events = xEventGroupCreate();
    s_operation_mutex = xSemaphoreCreateMutex();
    if (s_wifi_events == NULL || s_operation_mutex == NULL) {
        ESP_LOGE(TAG, "Failed to create Wi-Fi synchronization primitives");
        if (s_wifi_events != NULL) {
            vEventGroupDelete(s_wifi_events);
            s_wifi_events = NULL;
        }
        if (s_operation_mutex != NULL) {
            vSemaphoreDelete(s_operation_mutex);
            s_operation_mutex = NULL;
        }
        return ESP_ERR_NO_MEM;
    }

    const wifi_init_config_t driver_config = WIFI_INIT_CONFIG_DEFAULT();
    error = esp_wifi_init(&driver_config);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi driver initialization failed: %s", esp_err_to_name(error));
        return error;
    }

    error = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi event registration failed: %s", esp_err_to_name(error));
        return error;
    }

    error = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "IP event registration failed: %s", esp_err_to_name(error));
        return error;
    }

    error = esp_wifi_set_mode(WIFI_MODE_STA);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Setting station mode failed: %s", esp_err_to_name(error));
        return error;
    }

    error = esp_wifi_set_config(WIFI_IF_STA, &station_config);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Applying station configuration failed: %s", esp_err_to_name(error));
        return error;
    }

    s_initialized = true;
    ESP_LOGI(TAG, "Wi-Fi initialization completed; driver remains stopped");
    return ESP_OK;
}

esp_err_t greenhouse_wifi_start(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t error = take_operation_mutex();
    if (error != ESP_OK) {
        return error;
    }

    error = esp_wifi_start();
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Starting Wi-Fi driver failed: %s", esp_err_to_name(error));
        xSemaphoreGive(s_operation_mutex);
        return error;
    }

    s_started = true;
    ESP_LOGI(TAG, "Wi-Fi driver started");
    xSemaphoreGive(s_operation_mutex);
    return ESP_OK;
}

esp_err_t greenhouse_wifi_stop(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t error = take_operation_mutex();
    if (error != ESP_OK) {
        return error;
    }

    if (!s_started) {
        xSemaphoreGive(s_operation_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    xEventGroupClearBits(s_wifi_events, WIFI_CONNECTED_BIT | WIFI_RECONNECT_ENABLED_BIT);
    error = esp_wifi_stop();
    if (error == ESP_OK) {
        s_started = false;
        ESP_LOGI(TAG, "Wi-Fi driver stopped");
    } else {
        ESP_LOGE(TAG, "Stopping Wi-Fi driver failed: %s", esp_err_to_name(error));
    }
    xSemaphoreGive(s_operation_mutex);
    return error;
}

esp_err_t greenhouse_wifi_scan(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t error = take_operation_mutex();
    if (error != ESP_OK) {
        return error;
    }

    if (!s_started) {
        xSemaphoreGive(s_operation_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGI(TAG, "Scanning available networks");
    const wifi_scan_config_t scan_config = {
        .ssid = NULL,
        .bssid = NULL,
        .channel = 0,
        .show_hidden = false,
    };

    error = esp_wifi_scan_start(&scan_config, true);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Starting Wi-Fi scan failed: %s", esp_err_to_name(error));
        xSemaphoreGive(s_operation_mutex);
        return error;
    }

    uint16_t access_point_count = 0;
    error = esp_wifi_scan_get_ap_num(&access_point_count);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Reading scan result count failed: %s", esp_err_to_name(error));
        (void)clear_scan_results();
        xSemaphoreGive(s_operation_mutex);
        return error;
    }

    ESP_LOGI(TAG, "Found %u Wi-Fi networks", (unsigned int)access_point_count);
    if (access_point_count == 0) {
        error = clear_scan_results();
        xSemaphoreGive(s_operation_mutex);
        return error;
    }

    wifi_ap_record_t *records = calloc(access_point_count, sizeof(*records));
    if (records == NULL) {
        (void)clear_scan_results();
        xSemaphoreGive(s_operation_mutex);
        return ESP_ERR_NO_MEM;
    }

    error = esp_wifi_scan_get_ap_records(&access_point_count, records);
    if (error == ESP_OK) {
        for (uint16_t index = 0; index < access_point_count; ++index) {
            ESP_LOGI(TAG, "Network %u: SSID=%s | RSSI=%d | Channel=%u",
                     (unsigned int)(index + 1), records[index].ssid,
                     records[index].rssi, (unsigned int)records[index].primary);
        }
        ESP_LOGI(TAG, "Wi-Fi scan completed");
    } else {
        ESP_LOGE(TAG, "Retrieving scan records failed: %s", esp_err_to_name(error));
    }

    free(records);
    xSemaphoreGive(s_operation_mutex);
    return error;
}

esp_err_t greenhouse_wifi_connect(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t error = take_operation_mutex();
    if (error != ESP_OK) {
        return error;
    }

    if (!s_started) {
        xSemaphoreGive(s_operation_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    xEventGroupSetBits(s_wifi_events, WIFI_RECONNECT_ENABLED_BIT);
    if (greenhouse_wifi_is_connected()) {
        xSemaphoreGive(s_operation_mutex);
        return ESP_OK;
    }

    ESP_LOGI(TAG, "Connecting to configured access point");
    error = esp_wifi_connect();
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Starting Wi-Fi connection failed: %s", esp_err_to_name(error));
    }
    xSemaphoreGive(s_operation_mutex);
    return error;
}

esp_err_t greenhouse_wifi_disconnect(void)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t error = take_operation_mutex();
    if (error != ESP_OK) {
        return error;
    }

    if (!s_started) {
        xSemaphoreGive(s_operation_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    xEventGroupClearBits(s_wifi_events, WIFI_RECONNECT_ENABLED_BIT);
    error = esp_wifi_disconnect();
    if (error != ESP_OK) {
        xEventGroupSetBits(s_wifi_events, WIFI_RECONNECT_ENABLED_BIT);
        ESP_LOGE(TAG, "Disconnecting from access point failed: %s", esp_err_to_name(error));
    }
    xSemaphoreGive(s_operation_mutex);
    return error;
}

bool greenhouse_wifi_is_connected(void)
{
    return s_wifi_events != NULL &&
           (xEventGroupGetBits(s_wifi_events) & WIFI_CONNECTED_BIT) != 0;
}

esp_err_t greenhouse_wifi_wait_for_connection(uint32_t timeout_ms)
{
    if (!s_initialized || !s_started) {
        return ESP_ERR_INVALID_STATE;
    }

    const TickType_t timeout = timeout_ms == UINT32_MAX
                                   ? portMAX_DELAY
                                   : pdMS_TO_TICKS(timeout_ms);
    const EventBits_t bits = xEventGroupWaitBits(s_wifi_events, WIFI_CONNECTED_BIT,
                                                 pdFALSE, pdTRUE, timeout);
    if ((bits & WIFI_CONNECTED_BIT) == 0) {
        ESP_LOGW(TAG, "Timed out waiting for a station IP address");
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

esp_err_t greenhouse_wifi_resolve_mdns_host(const char *hostname,
                                             uint32_t timeout_ms,
                                             char *ipv4_address,
                                             size_t address_size)
{
    static const char suffix[] = ".local";
    if (hostname == NULL || ipv4_address == NULL || address_size < 16U || timeout_ms == 0U) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!greenhouse_wifi_is_connected()) {
        return ESP_ERR_INVALID_STATE;
    }

    const size_t hostname_length = strlen(hostname);
    const size_t suffix_length = sizeof(suffix) - 1U;
    if (hostname_length <= suffix_length ||
        strcasecmp(hostname + hostname_length - suffix_length, suffix) != 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!s_mdns_initialized) {
        const esp_err_t init_error = mdns_init();
        if (init_error != ESP_OK && init_error != ESP_ERR_INVALID_STATE) {
            ESP_LOGE(TAG, "mDNS initialization failed: %s", esp_err_to_name(init_error));
            return init_error;
        }
        s_mdns_initialized = true;
    }

    char short_hostname[64];
    const size_t short_length = hostname_length - suffix_length;
    if (short_length == 0U || short_length >= sizeof(short_hostname)) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(short_hostname, hostname, short_length);
    short_hostname[short_length] = '\0';

    esp_ip4_addr_t resolved_address = {0};
    const esp_err_t query_error = mdns_query_a(short_hostname, timeout_ms, &resolved_address);
    if (query_error != ESP_OK) {
        ESP_LOGW(TAG, "mDNS lookup failed for %s: %s", hostname, esp_err_to_name(query_error));
        return query_error;
    }

    const int written = snprintf(ipv4_address, address_size, IPSTR, IP2STR(&resolved_address));
    if (written < 0 || (size_t)written >= address_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    ESP_LOGI(TAG, "Resolved local host %s to %s", hostname, ipv4_address);
    return ESP_OK;
}
