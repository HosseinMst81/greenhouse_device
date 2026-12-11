#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef enum {
    GREENHOUSE_MQTT_EVENT_CONNECTED,
    GREENHOUSE_MQTT_EVENT_DISCONNECTED,
    GREENHOUSE_MQTT_EVENT_MESSAGE,
} greenhouse_mqtt_event_type_t;

typedef struct {
    greenhouse_mqtt_event_type_t type;
    const char *topic;
    const char *payload;
    size_t payload_length;
} greenhouse_mqtt_event_t;

typedef void (*greenhouse_mqtt_event_handler_t)(const greenhouse_mqtt_event_t *event,
                                                void *context);

/** Validate required local Device and broker settings without logging secrets. */
esp_err_t greenhouse_mqtt_validate_local_config(void);

/** Initialize the generic MQTT transport and register its internal event handler. */
esp_err_t greenhouse_mqtt_init(void);

/** Start the MQTT client. Automatic reconnect is disabled; callers control retries. */
esp_err_t greenhouse_mqtt_start(void);

/** Wait until the broker accepts the MQTT session. */
esp_err_t greenhouse_mqtt_wait_connected(uint32_t timeout_ms);

/** Wait for the current session to disconnect. */
esp_err_t greenhouse_mqtt_wait_disconnected(uint32_t timeout_ms);

/** Reconnect with bounded exponential backoff and jitter. */
esp_err_t greenhouse_mqtt_reconnect_bounded(void);

/** Calculate one bounded exponential reconnect delay with deterministic jitter input. */
uint32_t greenhouse_mqtt_reconnect_delay_ms(uint32_t base_delay_ms,
                                            uint32_t max_delay_ms,
                                            uint32_t attempt,
                                            uint32_t random_value);

/** Subscribe and wait for a successful broker SUBACK. */
esp_err_t greenhouse_mqtt_subscribe(const char *topic, int qos, uint32_t timeout_ms);

/** Publish and return the broker message identifier for later PUBACK confirmation. */
esp_err_t greenhouse_mqtt_publish(const char *topic, const char *payload,
                                  size_t payload_length, int qos, int *message_id);

/** Wait for the matching QoS 1 PUBACK. */
esp_err_t greenhouse_mqtt_wait_published(int message_id, uint32_t timeout_ms);

/** Register one application callback for complete incoming MQTT messages. */
esp_err_t greenhouse_mqtt_register_event_handler(greenhouse_mqtt_event_handler_t handler,
                                                  void *context);

/** Stop and destroy the MQTT client. */
esp_err_t greenhouse_mqtt_stop(void);
