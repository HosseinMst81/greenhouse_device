#include "greenhouse_time.h"

#include <time.h>
#include <sys/time.h>

#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"

#define GREENHOUSE_TIME_MIN_VALID_EPOCH 1577836800 /* 2020-01-01T00:00:00Z */
#define GREENHOUSE_TIME_MAX_RESOLVED_ADDRESSES 4
#define GREENHOUSE_TIME_SNTP_SERVER_COUNT 3

#if CONFIG_LWIP_SNTP_MAX_SERVERS < GREENHOUSE_TIME_SNTP_SERVER_COUNT
#error "CONFIG_LWIP_SNTP_MAX_SERVERS must allow the primary and both fallback servers"
#endif

static const char *TAG = "GREENHOUSE_TIME";
static bool s_utc_trusted;
static bool s_retry_task_started;
static portMUX_TYPE s_time_mux = portMUX_INITIALIZER_UNLOCKED;

static esp_err_t retry_sync_attempt(void *context)
{
    (void)context;
    const esp_err_t error = greenhouse_time_sync_utc();
    if (error != ESP_OK) {
        ESP_LOGW(TAG, "Runtime SNTP retry failed: %s (0x%x)",
                 esp_err_to_name(error), (unsigned int)error);
    }
    return error;
}

static void retry_sync_delay(uint32_t delay_ms, void *context)
{
    (void)context;
    ESP_LOGI(TAG, "Retrying SNTP synchronization in %lu seconds",
             (unsigned long)(delay_ms / 1000U));
    vTaskDelay(pdMS_TO_TICKS(delay_ms));
}

static void time_sync_retry_task(void *argument)
{
    (void)argument;
    greenhouse_time_retry_until_synced(retry_sync_attempt, retry_sync_delay, NULL);
    ESP_LOGI(TAG, "Runtime SNTP synchronization recovered; trusted UTC is available");
    vTaskDelete(NULL);
}

esp_err_t greenhouse_time_start_sync_retry_task(void)
{
    portENTER_CRITICAL(&s_time_mux);
    if (s_utc_trusted || s_retry_task_started) {
        portEXIT_CRITICAL(&s_time_mux);
        return ESP_OK;
    }
    s_retry_task_started = true;
    portEXIT_CRITICAL(&s_time_mux);
    const BaseType_t created = xTaskCreate(time_sync_retry_task, "sntp_retry", 4096,
                                           NULL, 4, NULL);
    if (created != pdPASS) {
        portENTER_CRITICAL(&s_time_mux);
        s_retry_task_started = false;
        portEXIT_CRITICAL(&s_time_mux);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t greenhouse_time_get_trusted_utc_milliseconds(uint64_t *milliseconds)
{
    if (milliseconds == NULL) return ESP_ERR_INVALID_ARG;
    portENTER_CRITICAL(&s_time_mux);
    const bool trusted = s_utc_trusted;
    portEXIT_CRITICAL(&s_time_mux);
    if (!trusted) return ESP_ERR_INVALID_STATE;
    struct timeval now;
    if (gettimeofday(&now, NULL) != 0 || now.tv_sec < GREENHOUSE_TIME_MIN_VALID_EPOCH) {
        return ESP_ERR_INVALID_STATE;
    }
    const uint64_t current_milliseconds = (uint64_t)now.tv_sec * 1000U +
                                         (uint64_t)now.tv_usec / 1000U;
    if (!greenhouse_time_utc_epoch_is_trusted(trusted, current_milliseconds)) {
        return ESP_ERR_INVALID_STATE;
    }
    *milliseconds = current_milliseconds;
    return ESP_OK;
}

esp_err_t greenhouse_time_get_utc_timestamp(char *timestamp, size_t timestamp_size)
{
    if (timestamp == NULL || timestamp_size < 25) {
        return ESP_ERR_INVALID_ARG;
    }
    struct timeval now;
    if (gettimeofday(&now, NULL) != 0 || now.tv_sec < GREENHOUSE_TIME_MIN_VALID_EPOCH) {
        ESP_LOGE(TAG, "System clock is not synchronized to a valid UTC time");
        return ESP_ERR_INVALID_STATE;
    }
    struct tm utc_time;
    if (gmtime_r(&now.tv_sec, &utc_time) == NULL ||
        strftime(timestamp, timestamp_size, "%Y-%m-%dT%H:%M:%S", &utc_time) != 19) {
        return ESP_ERR_INVALID_SIZE;
    }
    const int milliseconds = snprintf(timestamp + 19, timestamp_size - 19,
                                       ".%03ldZ", (long)(now.tv_usec / 1000));
    if (milliseconds != 5) return ESP_ERR_INVALID_SIZE;
    return greenhouse_time_is_valid_utc_timestamp(timestamp) ? ESP_OK : ESP_ERR_INVALID_STATE;
}

static esp_err_t diagnose_dns(const char *hostname)
{
    const struct addrinfo hints = {
        .ai_family = AF_INET,
        .ai_socktype = SOCK_DGRAM,
    };
    struct addrinfo *addresses = NULL;

    ESP_LOGI(TAG, "Resolving configured SNTP hostname: %s", hostname);
    const int dns_error = getaddrinfo(hostname, NULL, &hints, &addresses);
    if (dns_error != 0 || addresses == NULL) {
        ESP_LOGE(TAG, "DNS resolution failed for %s (getaddrinfo error: %d)",
                 hostname, dns_error);
        if (addresses != NULL) {
            freeaddrinfo(addresses);
        }
        return ESP_ERR_NOT_FOUND;
    }

    unsigned int address_count = 0;
    for (const struct addrinfo *entry = addresses;
         entry != NULL && address_count < GREENHOUSE_TIME_MAX_RESOLVED_ADDRESSES;
         entry = entry->ai_next) {
        if (entry->ai_family == AF_INET && entry->ai_addr != NULL) {
            const struct sockaddr_in *ipv4 = (const struct sockaddr_in *)entry->ai_addr;
            char address_text[INET_ADDRSTRLEN] = {0};
            if (inet_ntop(AF_INET, &ipv4->sin_addr, address_text,
                          sizeof(address_text)) != NULL) {
                ESP_LOGI(TAG, "SNTP DNS result %u: %s", address_count + 1, address_text);
                ++address_count;
            }
        }
    }
    freeaddrinfo(addresses);

    if (address_count == 0) {
        ESP_LOGE(TAG, "DNS returned no usable IPv4 address for %s", hostname);
        return ESP_ERR_NOT_FOUND;
    }

    ESP_LOGI(TAG, "DNS resolution succeeded (%u IPv4 address(es))", address_count);
    return ESP_OK;
}

static void log_clock_time(void)
{
    const time_t current_time = time(NULL);
    struct tm utc_time;
    if (current_time >= GREENHOUSE_TIME_MIN_VALID_EPOCH &&
        gmtime_r(&current_time, &utc_time) != NULL) {
        ESP_LOGI(TAG, "System UTC clock: %04d-%02d-%02dT%02d:%02d:%02dZ",
                 utc_time.tm_year + 1900, utc_time.tm_mon + 1, utc_time.tm_mday,
                 utc_time.tm_hour, utc_time.tm_min, utc_time.tm_sec);
    } else {
        ESP_LOGW(TAG, "System clock is not yet at a plausible UTC time (epoch: %lld)",
                 (long long)current_time);
    }
}

esp_err_t greenhouse_time_sync_utc(void)
{
    portENTER_CRITICAL(&s_time_mux);
    s_utc_trusted = false;
    portEXIT_CRITICAL(&s_time_mux);
    const char *server = CONFIG_GREENHOUSE_TIME_SNTP_SERVER;
    if (server[0] == '\0') {
        ESP_LOGE(TAG, "No SNTP server hostname is configured");
        return ESP_ERR_INVALID_ARG;
    }

    const char *servers[] = {
        server,
        CONFIG_GREENHOUSE_TIME_SNTP_FALLBACK_SERVER_1,
        CONFIG_GREENHOUSE_TIME_SNTP_FALLBACK_SERVER_2,
    };
    bool any_server_resolved = false;
    for (size_t index = 0; index < GREENHOUSE_TIME_SNTP_SERVER_COUNT; ++index) {
        const esp_err_t dns_error = diagnose_dns(servers[index]);
        if (dns_error == ESP_OK) {
            any_server_resolved = true;
        } else {
            ESP_LOGW(TAG, "SNTP server %s did not resolve; trying configured alternatives",
                     servers[index]);
        }
    }
    if (!any_server_resolved) {
        ESP_LOGE(TAG, "None of the configured SNTP servers resolved");
        return ESP_ERR_NOT_FOUND;
    }

    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
        GREENHOUSE_TIME_SNTP_SERVER_COUNT,
        ESP_SNTP_SERVER_LIST(CONFIG_GREENHOUSE_TIME_SNTP_SERVER,
                             CONFIG_GREENHOUSE_TIME_SNTP_FALLBACK_SERVER_1,
                             CONFIG_GREENHOUSE_TIME_SNTP_FALLBACK_SERVER_2));
    config.start = true;
    config.wait_for_sync = true;

    ESP_LOGI(TAG, "Initializing SNTP (automatic start enabled, timeout: %d ms)",
             CONFIG_GREENHOUSE_TIME_SYNC_TIMEOUT_MS);
    esp_err_t error = esp_netif_sntp_init(&config);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "SNTP initialization failed: %s (0x%x)",
                 esp_err_to_name(error), (unsigned int)error);
        return error;
    }

    ESP_LOGI(TAG, "Waiting for SNTP response (primary=%s, fallbacks=%s,%s)",
             servers[0], servers[1], servers[2]);
    error = esp_netif_sntp_sync_wait(pdMS_TO_TICKS(CONFIG_GREENHOUSE_TIME_SYNC_TIMEOUT_MS));

    if (error == ESP_ERR_TIMEOUT) {
        bool any_server_replied = false;
        for (unsigned int index = 0; index < GREENHOUSE_TIME_SNTP_SERVER_COUNT; ++index) {
            unsigned int reachability = 0;
            const esp_err_t reachability_error = esp_netif_sntp_reachability(index, &reachability);
            if (reachability_error == ESP_OK) {
                ESP_LOGW(TAG, "SNTP server %s reachability register: 0x%02x",
                         servers[index], reachability);
                any_server_replied = any_server_replied || reachability != 0;
            } else {
                ESP_LOGW(TAG, "Unable to read SNTP reachability for %s: %s",
                         servers[index], esp_err_to_name(reachability_error));
            }
        }
        if (!any_server_replied) {
            ESP_LOGE(TAG, "No configured SNTP server replied; outbound UDP/123 may be blocked by the hotspot or upstream firewall");
        } else {
            ESP_LOGW(TAG, "SNTP packets were received but synchronization was not confirmed; inspect the server responses and clock status");
        }
    }

    esp_netif_sntp_deinit();

    if (error != ESP_OK) {
        ESP_LOGE(TAG, "SNTP synchronization failed: %s (0x%x)",
                 esp_err_to_name(error), (unsigned int)error);
        log_clock_time();
        return error;
    }

    const time_t synchronized_time = time(NULL);
    if (synchronized_time < GREENHOUSE_TIME_MIN_VALID_EPOCH) {
        ESP_LOGE(TAG, "SNTP reported synchronization, but the system clock is not plausible");
        log_clock_time();
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGI(TAG, "UTC time synchronized successfully");
    portENTER_CRITICAL(&s_time_mux);
    s_utc_trusted = true;
    portEXIT_CRITICAL(&s_time_mux);
    log_clock_time();
    return ESP_OK;
}
