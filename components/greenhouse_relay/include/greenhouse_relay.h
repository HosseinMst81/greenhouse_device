#pragma once

#include <stdbool.h>

#include "esp_err.h"

typedef enum {
    GREENHOUSE_RELAY_CHANNEL_1 = 0,
    GREENHOUSE_RELAY_CHANNEL_2,
    GREENHOUSE_RELAY_CHANNEL_3,
    GREENHOUSE_RELAY_CHANNEL_4,
    GREENHOUSE_RELAY_CHANNEL_COUNT,
} greenhouse_relay_channel_t;

typedef enum {
    GREENHOUSE_RELAY_OFF = 0,
    GREENHOUSE_RELAY_ON = 1,
} greenhouse_relay_state_t;

/** Initialize the relay module. Only Channel 1 is wired/configured. */
esp_err_t greenhouse_relay_init(void);

/** Set a channel using logical ON/OFF semantics. */
esp_err_t greenhouse_relay_set(greenhouse_relay_channel_t channel,
                               greenhouse_relay_state_t state);

/** Read the last successfully commanded logical state. */
esp_err_t greenhouse_relay_get_state(greenhouse_relay_channel_t channel,
                                      greenhouse_relay_state_t *state);

/** Start the UART0 `relay` command interface. */
esp_err_t greenhouse_relay_console_start(void);
