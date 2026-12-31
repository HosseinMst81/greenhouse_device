#include "greenhouse_mqtt.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "greenhouse_wifi.h"
#include "mqtt_client.h"

#define MQTT_CONNECTED_BIT BIT0
#define MQTT_DISCONNECTED_BIT BIT1
#define MQTT_PUBLISHED_BIT BIT2
#define MQTT_SUBSCRIBED_BIT BIT3
#define MQTT_RX_TOPIC_MAX 128
#define MQTT_RX_PAYLOAD_MAX 8192
#define MQTT_APPLICATION_HANDLER_COUNT 4

static const char *TAG = "GREENHOUSE_MQTT";
static esp_mqtt_client_handle_t s_client;
static EventGroupHandle_t s_events;
static bool s_started;
static volatile bool s_connected;
static volatile int s_connection_refusal_code = -1;
static volatile int s_last_puback_id = -1;
static volatile int s_last_suback_id = -1;
static volatile int s_last_suback_code = -1;
static char s_rx_topic[MQTT_RX_TOPIC_MAX];
static char s_rx_payload[MQTT_RX_PAYLOAD_MAX + 1];
static size_t s_rx_expected_length;
static size_t s_rx_received_length;
typedef struct {
    greenhouse_mqtt_event_handler_t handler;
    void *context;
} mqtt_application_handler_t;
static mqtt_application_handler_t s_application_handlers[MQTT_APPLICATION_HANDLER_COUNT];
static size_t s_application_handler_count;
static portMUX_TYPE s_application_handler_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_subscribe_mutex;
static SemaphoreHandle_t s_publish_mutex;
static char s_broker_ip[16];
static bool s_broker_uses_mdns;

#if defined(GREENHOUSE_MQTT_CUSTOM_CA_CERT)
extern const uint8_t broker_ca_pem_start[] asm("_binary_broker_ca_pem_start");
#endif

static bool is_valid_device_uuid(const char *value)
{
    if (value == NULL || strlen(value) != 36) {
        return false;
    }
    for (size_t index = 0; index < 36; ++index) {
        if (index == 8 || index == 13 || index == 18 || index == 23) {
            if (value[index] != '-') {
                return false;
            }
        } else if (!isxdigit((unsigned char)value[index])) {
            return false;
        }
    }
    return true;
}

esp_err_t greenhouse_mqtt_validate_local_config(void)
{
    const size_t api_key_length = strlen(CONFIG_GREENHOUSE_MQTT_PROVISIONED_DEVICE_API_KEY);
    const size_t host_length = strlen(CONFIG_GREENHOUSE_MQTT_BROKER_HOST);
    if (!is_valid_device_uuid(CONFIG_GREENHOUSE_MQTT_DEVICE_ID)) {
        ESP_LOGE(TAG, "Device ID is missing or is not a UUID; configure the provisioned Device ID");
        return ESP_ERR_INVALID_ARG;
    }
    if (api_key_length == 0 || api_key_length > 256) {
        ESP_LOGE(TAG, "Device API key is missing or exceeds the 256-byte limit");
        return ESP_ERR_INVALID_ARG;
    }
    if (host_length == 0 || host_length > 253) {
        ESP_LOGE(TAG, "MQTT broker hostname is missing or invalid");
        return ESP_ERR_INVALID_ARG;
    }
    if (CONFIG_GREENHOUSE_MQTT_BROKER_PORT < 1 ||
        CONFIG_GREENHOUSE_MQTT_BROKER_PORT > 65535 ||
        CONFIG_GREENHOUSE_MQTT_RECONNECT_BASE_DELAY_MS >
            CONFIG_GREENHOUSE_MQTT_RECONNECT_MAX_DELAY_MS) {
        ESP_LOGE(TAG, "MQTT port or reconnect delay configuration is invalid");
        return ESP_ERR_INVALID_ARG;
    }
    ESP_LOGI(TAG, "Local Device identity and MQTT endpoint configuration are present");
    ESP_LOGI(TAG, "MQTT transport security: %s",
#if CONFIG_GREENHOUSE_MQTT_USE_TLS
             "TLS with certificate verification"
#else
             "unencrypted TCP"
#endif
    );
    return ESP_OK;
}

static esp_err_t refresh_mdns_broker_address(void)
{
    static const char suffix[] = ".local";
    const char *configured_host = CONFIG_GREENHOUSE_MQTT_BROKER_HOST;
    const size_t host_length = strlen(configured_host);
    const size_t suffix_length = sizeof(suffix) - 1U;
    s_broker_uses_mdns = host_length > suffix_length &&
        strcasecmp(configured_host + host_length - suffix_length, suffix) == 0;
    if (!s_broker_uses_mdns) return ESP_OK;
    if (!greenhouse_wifi_is_connected()) {
        snprintf(s_broker_ip, sizeof(s_broker_ip), "0.0.0.0");
        ESP_LOGW(TAG, "Wi-Fi is not connected yet; broker mDNS lookup will run on the first reconnect");
        return ESP_OK;
    }
    return greenhouse_wifi_resolve_mdns_host(configured_host, 5000U,
                                              s_broker_ip, sizeof(s_broker_ip));
}

static void notify_application(greenhouse_mqtt_event_type_t type,
                               const char *topic, const char *payload, size_t payload_length)
{
    mqtt_application_handler_t handlers[MQTT_APPLICATION_HANDLER_COUNT];
    size_t handler_count;
    portENTER_CRITICAL(&s_application_handler_mux);
    handler_count = s_application_handler_count;
    memcpy(handlers, s_application_handlers, handler_count * sizeof(handlers[0]));
    portEXIT_CRITICAL(&s_application_handler_mux);
    const greenhouse_mqtt_event_t event = {
        .type = type,
        .topic = topic,
        .payload = payload,
        .payload_length = payload_length,
    };
    for (size_t index = 0; index < handler_count; ++index) {
        if (handlers[index].handler != NULL) {
            handlers[index].handler(&event, handlers[index].context);
        }
    }
}

static void mqtt_event_handler(void *handler_args, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    (void)handler_args;
    (void)base;
    const esp_mqtt_event_handle_t event = event_data;
    if (event == NULL || s_events == NULL) {
        return;
    }

    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:
        s_connected = true;
        s_connection_refusal_code = -1;
        xEventGroupClearBits(s_events, MQTT_DISCONNECTED_BIT);
        xEventGroupSetBits(s_events, MQTT_CONNECTED_BIT);
        ESP_LOGI(TAG, "MQTT CONNECT accepted by broker (session_present=%d)",
                 event->session_present);
        notify_application(GREENHOUSE_MQTT_EVENT_CONNECTED, NULL, NULL, 0);
        break;
    case MQTT_EVENT_DISCONNECTED:
        s_connected = false;
        xEventGroupClearBits(s_events, MQTT_CONNECTED_BIT);
        xEventGroupSetBits(s_events, MQTT_DISCONNECTED_BIT);
        if (event->error_handle != NULL) {
            ESP_LOGW(TAG, "Broker disconnected: error_type=%d esp_err=0x%x tls_err=0x%x socket_errno=%d",
                     event->error_handle->error_type,
                     (unsigned int)event->error_handle->esp_tls_last_esp_err,
                     event->error_handle->esp_tls_stack_err,
                     event->error_handle->esp_transport_sock_errno);
        } else {
            ESP_LOGW(TAG, "Broker disconnected without a transport error detail; bounded reconnect policy is available to the caller");
        }
        notify_application(GREENHOUSE_MQTT_EVENT_DISCONNECTED, NULL, NULL, 0);
        break;
    case MQTT_EVENT_PUBLISHED:
        s_last_puback_id = event->msg_id;
        xEventGroupSetBits(s_events, MQTT_PUBLISHED_BIT);
        ESP_LOGI(TAG, "MQTT PUBACK received for message id=%d", event->msg_id);
        break;
    case MQTT_EVENT_SUBSCRIBED:
        s_last_suback_id = event->msg_id;
        s_last_suback_code = event->data != NULL && event->data_len > 0
                                 ? (unsigned char)event->data[0]
                                 : 0x80;
        xEventGroupSetBits(s_events, MQTT_SUBSCRIBED_BIT);
        ESP_LOGI(TAG, "MQTT SUBACK received for message id=%d, granted qos=%d",
                 event->msg_id, s_last_suback_code);
        break;
    case MQTT_EVENT_DATA: {
        if (event->current_data_offset == 0) {
            s_rx_received_length = 0;
            s_rx_expected_length = (size_t)event->total_data_len;
            if (event->topic == NULL || event->topic_len <= 0 ||
                (size_t)event->topic_len >= sizeof(s_rx_topic) ||
                s_rx_expected_length == 0 ||
                s_rx_expected_length > MQTT_RX_PAYLOAD_MAX) {
                ESP_LOGW(TAG, "Discarding incoming MQTT message outside supported limits");
                s_rx_expected_length = 0;
                break;
            }
            memcpy(s_rx_topic, event->topic, (size_t)event->topic_len);
            s_rx_topic[event->topic_len] = '\0';
        }
        if (s_rx_expected_length == 0 || event->data == NULL || event->data_len < 0 ||
            (size_t)event->current_data_offset != s_rx_received_length ||
            (size_t)event->data_len > s_rx_expected_length - s_rx_received_length) {
            ESP_LOGW(TAG, "Discarding malformed or oversized MQTT data fragment");
            s_rx_expected_length = 0;
            break;
        }
        memcpy(s_rx_payload + s_rx_received_length, event->data, (size_t)event->data_len);
        s_rx_received_length += (size_t)event->data_len;
        if (s_rx_received_length == s_rx_expected_length) {
            s_rx_payload[s_rx_received_length] = '\0';
            ESP_LOGI(TAG, "Received MQTT application message on %s (%u bytes)",
                     s_rx_topic, (unsigned int)s_rx_received_length);
            notify_application(GREENHOUSE_MQTT_EVENT_MESSAGE, s_rx_topic,
                               s_rx_payload, s_rx_received_length);
            s_rx_expected_length = 0;
        }
        break;
    }
    case MQTT_EVENT_ERROR:
        if (event->error_handle != NULL) {
            if (event->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
                s_connection_refusal_code = event->error_handle->connect_return_code;
                if (s_connection_refusal_code == 4) {
                    ESP_LOGE(TAG, "MQTT authentication rejected: broker reported bad username or password");
                } else if (s_connection_refusal_code == 5) {
                    ESP_LOGE(TAG, "MQTT authorization rejected: broker reported not authorized");
                } else {
                    ESP_LOGE(TAG, "Broker refused MQTT connection (reason=%d)",
                             s_connection_refusal_code);
                }
            } else {
                ESP_LOGE(TAG, "MQTT transport error (type=%d, esp_err=0x%x, tls=0x%x, socket=%d)",
                         event->error_handle->error_type,
                         (unsigned int)event->error_handle->esp_tls_last_esp_err,
                         event->error_handle->esp_tls_stack_err,
                         event->error_handle->esp_transport_sock_errno);
            }
        } else {
            ESP_LOGE(TAG, "MQTT client reported an unspecified error");
        }
        break;
    default:
        break;
    }
}

esp_err_t greenhouse_mqtt_init(void)
{
    if (s_client != NULL) {
        return ESP_OK;
    }
    if (s_events == NULL) {
        s_events = xEventGroupCreate();
        if (s_events == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (s_subscribe_mutex == NULL) s_subscribe_mutex = xSemaphoreCreateMutex();
    if (s_publish_mutex == NULL) s_publish_mutex = xSemaphoreCreateMutex();
    if (s_subscribe_mutex == NULL || s_publish_mutex == NULL) return ESP_ERR_NO_MEM;

    const esp_err_t resolve_error = refresh_mdns_broker_address();
    if (resolve_error != ESP_OK) {
        ESP_LOGE(TAG, "Unable to resolve configured broker host %s: %s",
                 CONFIG_GREENHOUSE_MQTT_BROKER_HOST, esp_err_to_name(resolve_error));
        return resolve_error;
    }

    const esp_mqtt_client_config_t config = {
        .broker = {
            .address = {
                .hostname = s_broker_uses_mdns ? s_broker_ip : CONFIG_GREENHOUSE_MQTT_BROKER_HOST,
                .transport =
#if CONFIG_GREENHOUSE_MQTT_USE_TLS
                    MQTT_TRANSPORT_OVER_SSL,
#else
                    MQTT_TRANSPORT_OVER_TCP,
#endif
                .port = CONFIG_GREENHOUSE_MQTT_BROKER_PORT,
            },
            .verification = {
#if CONFIG_GREENHOUSE_MQTT_USE_TLS
#if defined(GREENHOUSE_MQTT_CUSTOM_CA_CERT)
                .certificate = (const char *)broker_ca_pem_start,
#else
                .crt_bundle_attach = esp_crt_bundle_attach,
#endif
                .skip_cert_common_name_check = false,
                .common_name = s_broker_uses_mdns ? CONFIG_GREENHOUSE_MQTT_BROKER_HOST : NULL,
#endif
            },
        },
        .credentials = {
            .username = CONFIG_GREENHOUSE_MQTT_DEVICE_ID,
            .client_id = CONFIG_GREENHOUSE_MQTT_DEVICE_ID,
            .authentication = {
                .password = CONFIG_GREENHOUSE_MQTT_PROVISIONED_DEVICE_API_KEY,
            },
        },
        .session = {
            .keepalive = CONFIG_GREENHOUSE_MQTT_KEEPALIVE_SECONDS,
            .disable_clean_session = true,
            .protocol_ver = MQTT_PROTOCOL_V_3_1_1,
        },
        .network = {
            .timeout_ms = CONFIG_GREENHOUSE_MQTT_CONNECT_TIMEOUT_MS,
            .disable_auto_reconnect = true,
        },
    };

    s_client = esp_mqtt_client_init(&config);
    if (s_client == NULL) {
        ESP_LOGE(TAG, "MQTT client initialization failed");
        return ESP_ERR_NO_MEM;
    }
    const esp_err_t error = esp_mqtt_client_register_event(
        s_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "MQTT event registration failed: %s", esp_err_to_name(error));
        esp_mqtt_client_destroy(s_client);
        s_client = NULL;
        return error;
    }
    ESP_LOGI(TAG, "Generic MQTT client initialized (keepalive=%d seconds)",
             CONFIG_GREENHOUSE_MQTT_KEEPALIVE_SECONDS);
    return ESP_OK;
}

esp_err_t greenhouse_mqtt_start(void)
{
    if (s_client == NULL || s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    const esp_err_t error = esp_mqtt_client_start(s_client);
    if (error == ESP_OK) {
        s_started = true;
        ESP_LOGI(TAG, "MQTT client started");
    } else {
        ESP_LOGE(TAG, "MQTT client start failed: %s (0x%x)",
                 esp_err_to_name(error), (unsigned int)error);
    }
    return error;
}

esp_err_t greenhouse_mqtt_wait_connected(uint32_t timeout_ms)
{
    if (s_client == NULL || !s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_connected) {
        return ESP_OK;
    }
    const EventBits_t bits = xEventGroupWaitBits(s_events, MQTT_CONNECTED_BIT,
                                                  pdTRUE, pdFALSE,
                                                  pdMS_TO_TICKS(timeout_ms));
    // A CONNECTED event can be followed by DISCONNECTED before this waiter
    // resumes. Do not report that stale CONNACK as a currently live session.
    if (s_connected) {
        return ESP_OK;
    }
    if ((bits & MQTT_CONNECTED_BIT) != 0) {
        ESP_LOGW(TAG, "MQTT CONNECT was followed by disconnect before connection wait completed");
        return ESP_ERR_INVALID_STATE;
    }
    if (s_connection_refusal_code == 4 || s_connection_refusal_code == 5) {
        return ESP_ERR_NOT_ALLOWED;
    }
    ESP_LOGE(TAG, "MQTT connection timed out after %u ms", (unsigned int)timeout_ms);
    return ESP_ERR_TIMEOUT;
}

esp_err_t greenhouse_mqtt_wait_disconnected(uint32_t timeout_ms)
{
    if (s_client == NULL || !s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!s_connected) {
        return ESP_OK;
    }
    const EventBits_t bits = xEventGroupWaitBits(s_events, MQTT_DISCONNECTED_BIT,
                                                  pdTRUE, pdFALSE,
                                                  pdMS_TO_TICKS(timeout_ms));
    if ((bits & MQTT_DISCONNECTED_BIT) != 0 || !s_connected) {
        return ESP_OK;
    }
    ESP_LOGE(TAG, "Expected MQTT session invalidation was not observed within %u ms",
             (unsigned int)timeout_ms);
    return ESP_ERR_TIMEOUT;
}

esp_err_t greenhouse_mqtt_reconnect_bounded(void)
{
    if (s_client == NULL || !s_started || s_connected) {
        return s_connected ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    for (int attempt = 1; attempt <= CONFIG_GREENHOUSE_MQTT_RECONNECT_MAX_ATTEMPTS; ++attempt) {
        const uint32_t delay_ms = greenhouse_mqtt_reconnect_delay_ms(
            CONFIG_GREENHOUSE_MQTT_RECONNECT_BASE_DELAY_MS,
            CONFIG_GREENHOUSE_MQTT_RECONNECT_MAX_DELAY_MS,
            (uint32_t)attempt, esp_random());
        ESP_LOGW(TAG, "Reconnect attempt %d/%d in %u ms",
                 attempt, CONFIG_GREENHOUSE_MQTT_RECONNECT_MAX_ATTEMPTS,
                 (unsigned int)delay_ms);
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
        if (s_broker_uses_mdns) {
            char resolved_ip[sizeof(s_broker_ip)];
            const esp_err_t resolve_error = greenhouse_wifi_resolve_mdns_host(
                CONFIG_GREENHOUSE_MQTT_BROKER_HOST, 5000U, resolved_ip, sizeof(resolved_ip));
            if (resolve_error != ESP_OK) {
                ESP_LOGW(TAG, "Broker mDNS refresh failed on reconnect attempt %d: %s",
                         attempt, esp_err_to_name(resolve_error));
                continue;
            }
            if (strcmp(resolved_ip, s_broker_ip) != 0) {
                char broker_uri[64];
                const int uri_length = snprintf(broker_uri, sizeof(broker_uri),
                    "mqtts://%s:%d", resolved_ip, CONFIG_GREENHOUSE_MQTT_BROKER_PORT);
                if (uri_length < 0 || (size_t)uri_length >= sizeof(broker_uri)) {
                    return ESP_ERR_INVALID_SIZE;
                }
                const esp_err_t uri_error = esp_mqtt_client_set_uri(s_client, broker_uri);
                if (uri_error != ESP_OK) {
                    ESP_LOGW(TAG, "Updating broker address failed: %s", esp_err_to_name(uri_error));
                    continue;
                }
                snprintf(s_broker_ip, sizeof(s_broker_ip), "%s", resolved_ip);
                ESP_LOGI(TAG, "Broker address refreshed after network change; TLS identity remains %s",
                         CONFIG_GREENHOUSE_MQTT_BROKER_HOST);
            }
        }
        const esp_err_t reconnect_error = esp_mqtt_client_reconnect(s_client);
        if (reconnect_error == ESP_OK) {
            const esp_err_t wait_error = greenhouse_mqtt_wait_connected(
                CONFIG_GREENHOUSE_MQTT_CONNECT_TIMEOUT_MS);
            if (wait_error == ESP_OK) {
                ESP_LOGI(TAG, "Broker accepted MQTT CONNECT on reconnect attempt %d", attempt);
                return ESP_OK;
            }
            if (wait_error == ESP_ERR_NOT_ALLOWED) {
                ESP_LOGE(TAG, "MQTT reconnect stopped because the broker rejected Device credentials or authorization");
                return wait_error;
            }
        } else {
            ESP_LOGW(TAG, "Reconnect request failed on attempt %d: %s",
                     attempt, esp_err_to_name(reconnect_error));
        }
    }
    ESP_LOGE(TAG, "MQTT reconnect attempts exhausted");
    return ESP_FAIL;
}

esp_err_t greenhouse_mqtt_subscribe(const char *topic, int qos, uint32_t timeout_ms)
{
    if (s_client == NULL || !s_connected || topic == NULL || qos < 0 || qos > 2 || s_subscribe_mutex == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(s_subscribe_mutex, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) return ESP_ERR_TIMEOUT;
    xEventGroupClearBits(s_events, MQTT_SUBSCRIBED_BIT);
    s_last_suback_id = -1;
    s_last_suback_code = -1;
    const int message_id = esp_mqtt_client_subscribe(s_client, topic, qos);
    if (message_id < 0) {
        ESP_LOGE(TAG, "MQTT subscribe request failed for %s", topic);
        xSemaphoreGive(s_subscribe_mutex);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "MQTT subscribe attempt: topic=%s qos=%d message_id=%d",
             topic, qos, message_id);
    const EventBits_t bits = xEventGroupWaitBits(s_events, MQTT_SUBSCRIBED_BIT,
                                                  pdTRUE, pdFALSE,
                                                  pdMS_TO_TICKS(timeout_ms));
    if ((bits & MQTT_SUBSCRIBED_BIT) == 0 || s_last_suback_id != message_id) {
        if (!s_connected) {
            ESP_LOGE(TAG, "MQTT disconnected before SUBACK for %s (message id=%d)", topic, message_id);
            xSemaphoreGive(s_subscribe_mutex);
            return ESP_ERR_INVALID_STATE;
        }
        ESP_LOGE(TAG, "MQTT SUBACK timed out for %s", topic);
        xSemaphoreGive(s_subscribe_mutex);
        return ESP_ERR_TIMEOUT;
    }
    if (s_last_suback_code != qos) {
        ESP_LOGE(TAG, "Broker did not grant requested qos=%d for %s (granted=%d)",
                 qos, topic, s_last_suback_code);
        xSemaphoreGive(s_subscribe_mutex);
        return ESP_ERR_NOT_ALLOWED;
    }
    ESP_LOGI(TAG, "Subscribed to %s at qos=%d", topic, s_last_suback_code);
    xSemaphoreGive(s_subscribe_mutex);
    return ESP_OK;
}

esp_err_t greenhouse_mqtt_publish(const char *topic, const char *payload,
                                  size_t payload_length, int qos, int *message_id)
{
    if (s_client == NULL || !s_connected || topic == NULL || payload == NULL ||
        payload_length == 0 || payload_length > 16384 || qos < 0 || qos > 2 ||
        message_id == NULL || payload_length > INT32_MAX || s_publish_mutex == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(s_publish_mutex, pdMS_TO_TICKS(CONFIG_GREENHOUSE_MQTT_CONNECT_TIMEOUT_MS)) != pdTRUE) return ESP_ERR_TIMEOUT;
    xEventGroupClearBits(s_events, MQTT_PUBLISHED_BIT);
    s_last_puback_id = -1;
    ESP_LOGI(TAG, "MQTT publish attempt: topic=%s qos=%d bytes=%u",
             topic, qos, (unsigned int)payload_length);
    const int id = esp_mqtt_client_publish(s_client, topic, payload,
                                            (int)payload_length, qos, 0);
    if (id < 0) {
        ESP_LOGE(TAG, "MQTT publish request failed for %s", topic);
        xSemaphoreGive(s_publish_mutex);
        return ESP_FAIL;
    }
    *message_id = id;
    ESP_LOGI(TAG, "MQTT publish accepted by client: topic=%s qos=%d bytes=%u message_id=%d",
             topic, qos, (unsigned int)payload_length, id);
    return ESP_OK;
}

esp_err_t greenhouse_mqtt_wait_published(int message_id, uint32_t timeout_ms)
{
    if (s_client == NULL || message_id < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_last_puback_id == message_id) {
        xSemaphoreGive(s_publish_mutex);
        return ESP_OK;
    }
    const EventBits_t bits = xEventGroupWaitBits(s_events, MQTT_PUBLISHED_BIT,
                                                  pdTRUE, pdFALSE,
                                                  pdMS_TO_TICKS(timeout_ms));
    if ((bits & MQTT_PUBLISHED_BIT) == 0 || s_last_puback_id != message_id) {
        if (!s_connected) {
            ESP_LOGE(TAG, "MQTT disconnected before PUBACK for message id=%d", message_id);
            xSemaphoreGive(s_publish_mutex);
            return ESP_ERR_INVALID_STATE;
        }
        ESP_LOGE(TAG, "MQTT PUBACK timed out for message id=%d", message_id);
        xSemaphoreGive(s_publish_mutex);
        return ESP_ERR_TIMEOUT;
    }
    xSemaphoreGive(s_publish_mutex);
    return ESP_OK;
}

esp_err_t greenhouse_mqtt_register_event_handler(greenhouse_mqtt_event_handler_t handler,
                                                  void *context)
{
    if (handler == NULL) return ESP_ERR_INVALID_ARG;
    portENTER_CRITICAL(&s_application_handler_mux);
    if (s_application_handler_count >= MQTT_APPLICATION_HANDLER_COUNT) {
        portEXIT_CRITICAL(&s_application_handler_mux);
        return ESP_ERR_NO_MEM;
    }
    for (size_t index = 0; index < s_application_handler_count; ++index) {
        if (s_application_handlers[index].handler == handler && s_application_handlers[index].context == context) {
            portEXIT_CRITICAL(&s_application_handler_mux);
            return ESP_ERR_INVALID_STATE;
        }
    }
    s_application_handlers[s_application_handler_count++] = (mqtt_application_handler_t){ handler, context };
    portEXIT_CRITICAL(&s_application_handler_mux);
    return ESP_OK;
}

esp_err_t greenhouse_mqtt_stop(void)
{
    esp_err_t result = ESP_OK;
    if (s_client != NULL) {
        if (s_started) {
            result = esp_mqtt_client_stop(s_client);
            s_started = false;
        }
        const esp_err_t destroy_error = esp_mqtt_client_destroy(s_client);
        if (result == ESP_OK) {
            result = destroy_error;
        }
        s_client = NULL;
        s_connected = false;
    }
    if (s_events != NULL) {
        vEventGroupDelete(s_events);
        s_events = NULL;
    }
    portENTER_CRITICAL(&s_application_handler_mux);
    memset(s_application_handlers, 0, sizeof(s_application_handlers));
    s_application_handler_count = 0;
    portEXIT_CRITICAL(&s_application_handler_mux);
    ESP_LOGI(TAG, "MQTT client stopped and released");
    return result;
}
