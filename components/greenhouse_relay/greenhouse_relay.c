#include "greenhouse_relay.h"

#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_console.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define RELAY_CHANNEL_1_GPIO ((gpio_num_t)CONFIG_GREENHOUSE_RELAY_GPIO)
#define RELAY_ACTIVE_LEVEL 0
#define RELAY_INACTIVE_LEVEL 1

static const char *TAG = "GREENHOUSE_RELAY";
static bool s_initialized;
static greenhouse_relay_state_t s_channel_1_state = GREENHOUSE_RELAY_OFF;
static bool s_console_started;

#if CONFIG_GREENHOUSE_RELAY_STARTUP_TEST
static void run_startup_click_test(void)
{
    ESP_LOGW(TAG,
             "Bounded relay startup test enabled: GPIO%d, cycles=%d; relay contacts must remain unloaded",
             (int)RELAY_CHANNEL_1_GPIO,
             CONFIG_GREENHOUSE_RELAY_STARTUP_TEST_CYCLES);

    esp_err_t test_error = ESP_OK;
    for (int cycle = 1; cycle <= CONFIG_GREENHOUSE_RELAY_STARTUP_TEST_CYCLES; ++cycle) {
        ESP_LOGI(TAG, "Startup click test cycle %d/%d: ON",
                 cycle, CONFIG_GREENHOUSE_RELAY_STARTUP_TEST_CYCLES);
        test_error = greenhouse_relay_set(GREENHOUSE_RELAY_CHANNEL_1, GREENHOUSE_RELAY_ON);
        if (test_error != ESP_OK) break;

        vTaskDelay(pdMS_TO_TICKS(500));

        ESP_LOGI(TAG, "Startup click test cycle %d/%d: OFF",
                 cycle, CONFIG_GREENHOUSE_RELAY_STARTUP_TEST_CYCLES);
        test_error = greenhouse_relay_set(GREENHOUSE_RELAY_CHANNEL_1, GREENHOUSE_RELAY_OFF);
        if (test_error != ESP_OK) break;

        vTaskDelay(pdMS_TO_TICKS(500));
    }

    /* A failed pad readback means the external circuit is holding the pin at
     * an unexpected level. Do not repeatedly drive against that load. */
    if (test_error == ESP_ERR_INVALID_RESPONSE) {
        ESP_LOGE(TAG, "Startup test stopped because GPIO readback did not follow the command; inspect the wiring/input stage before retrying");
        return;
    }

    /* Always make a final best-effort OFF command after ordinary GPIO errors. */
    const esp_err_t final_off_error =
        greenhouse_relay_set(GREENHOUSE_RELAY_CHANNEL_1, GREENHOUSE_RELAY_OFF);
    if (final_off_error != ESP_OK) {
        ESP_LOGE(TAG, "Startup test could not confirm final OFF state: %s (0x%x)",
                 esp_err_to_name(final_off_error), (unsigned int)final_off_error);
    } else if (test_error != ESP_OK) {
        ESP_LOGE(TAG, "Startup test stopped after GPIO error: %s (0x%x); final OFF command succeeded",
                 esp_err_to_name(test_error), (unsigned int)test_error);
    } else {
        ESP_LOGI(TAG, "Startup click test completed; Channel 1 is OFF");
    }
}
#endif

static esp_err_t validate_channel(greenhouse_relay_channel_t channel)
{
    if (channel < GREENHOUSE_RELAY_CHANNEL_1 || channel >= GREENHOUSE_RELAY_CHANNEL_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    if (channel != GREENHOUSE_RELAY_CHANNEL_1) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}

esp_err_t greenhouse_relay_init(void)
{
#if !CONFIG_GREENHOUSE_RELAY_GPIO_ENABLE
    s_initialized = false;
    s_channel_1_state = GREENHOUSE_RELAY_OFF;
    ESP_LOGW(TAG, "GPIO control disabled; Channel 1 is not electrically driven");
    return ESP_OK;
#else
    if (s_initialized) return ESP_OK;

    /* Preload the active-low inactive level before enabling the output driver. */
    esp_err_t error = gpio_set_level(RELAY_CHANNEL_1_GPIO, RELAY_INACTIVE_LEVEL);
    if (error != ESP_OK) return error;

    const gpio_config_t config = {
        .pin_bit_mask = 1ULL << RELAY_CHANNEL_1_GPIO,
        /* Enable the input path as well: gpio_get_level() samples the pad
         * input signal, not the output latch. Without GPIO_MODE_INPUT the
         * readback can remain LOW even while the output is driven HIGH. */
        .mode = GPIO_MODE_INPUT_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    error = gpio_config(&config);
    if (error != ESP_OK) return error;

    error = gpio_set_level(RELAY_CHANNEL_1_GPIO, RELAY_INACTIVE_LEVEL);
    if (error != ESP_OK) return error;

    s_channel_1_state = GREENHOUSE_RELAY_OFF;
    s_initialized = true;
    ESP_LOGI(TAG, "Channel 1 initialized OFF (GPIO%d=HIGH, active-low)",
             (int)RELAY_CHANNEL_1_GPIO);
#if CONFIG_GREENHOUSE_RELAY_STARTUP_TEST
    run_startup_click_test();
#endif
    return ESP_OK;
#endif
}

esp_err_t greenhouse_relay_set(greenhouse_relay_channel_t channel,
                               greenhouse_relay_state_t state)
{
    esp_err_t error = validate_channel(channel);
    if (error != ESP_OK) return error;
    if (state != GREENHOUSE_RELAY_OFF && state != GREENHOUSE_RELAY_ON) {
        return ESP_ERR_INVALID_ARG;
    }
#if !CONFIG_GREENHOUSE_RELAY_GPIO_ENABLE
    return ESP_ERR_INVALID_STATE;
#else
    if (!s_initialized) return ESP_ERR_INVALID_STATE;

    const int level = (state == GREENHOUSE_RELAY_ON) ? RELAY_ACTIVE_LEVEL : RELAY_INACTIVE_LEVEL;
    error = gpio_set_level(RELAY_CHANNEL_1_GPIO, level);
    if (error != ESP_OK) return error;

    /* Allow the output pad and the relay input network to settle before
     * sampling the physical pad. This is diagnostic readback, not contact
     * feedback from the relay itself. */
    esp_rom_delay_us(1000);

    const int observed_level = gpio_get_level(RELAY_CHANNEL_1_GPIO);
    if (observed_level != level) {
        ESP_LOGE(TAG, "Channel 1 GPIO%d readback mismatch: requested=%d observed=%d",
                 (int)RELAY_CHANNEL_1_GPIO, level, observed_level);
        return ESP_ERR_INVALID_RESPONSE;
    }

    s_channel_1_state = state;
    ESP_LOGI(TAG, "Channel 1 -> %s; GPIO%d requested=%s readback=%s",
             state == GREENHOUSE_RELAY_ON ? "ON" : "OFF",
             (int)RELAY_CHANNEL_1_GPIO,
             level == 0 ? "LOW" : "HIGH",
             observed_level == 0 ? "LOW" : "HIGH");
    return ESP_OK;
#endif
}

esp_err_t greenhouse_relay_get_state(greenhouse_relay_channel_t channel,
                                      greenhouse_relay_state_t *state)
{
    if (state == NULL) return ESP_ERR_INVALID_ARG;
    const esp_err_t error = validate_channel(channel);
    if (error != ESP_OK) return error;
#if !CONFIG_GREENHOUSE_RELAY_GPIO_ENABLE
    return ESP_ERR_INVALID_STATE;
#else
    if (!s_initialized) return ESP_ERR_INVALID_STATE;
    *state = s_channel_1_state;
    return ESP_OK;
#endif
}

static void print_command_help(void)
{
    printf("Relay commands (Channel 1):\n"
           "  relay on      Activate Channel 1\n"
           "  relay off     Deactivate Channel 1\n"
           "  relay toggle  Switch Channel 1 to the opposite state\n"
           "  relay status  Show Channel 1 logical state\n"
           "  relay help    Show this help\n");
}

static int relay_command(int argc, char **argv)
{
    if (argc != 2 || strcmp(argv[1], "help") == 0) {
        print_command_help();
        return argc == 2 ? 0 : 1;
    }

    if (strcmp(argv[1], "on") == 0 || strcmp(argv[1], "off") == 0 ||
        strcmp(argv[1], "toggle") == 0) {
        greenhouse_relay_state_t requested = GREENHOUSE_RELAY_OFF;
        if (strcmp(argv[1], "toggle") == 0) {
            greenhouse_relay_state_t current = GREENHOUSE_RELAY_OFF;
            const esp_err_t state_error =
                greenhouse_relay_get_state(GREENHOUSE_RELAY_CHANNEL_1, &current);
            if (state_error != ESP_OK) {
                printf("[RELAY] ERROR: Channel 1 state unavailable: %s (0x%x)\n",
                       esp_err_to_name(state_error), (unsigned int)state_error);
                return 1;
            }
            requested = current == GREENHOUSE_RELAY_ON ? GREENHOUSE_RELAY_OFF : GREENHOUSE_RELAY_ON;
        } else {
            requested = strcmp(argv[1], "on") == 0 ? GREENHOUSE_RELAY_ON : GREENHOUSE_RELAY_OFF;
        }
        const esp_err_t error = greenhouse_relay_set(GREENHOUSE_RELAY_CHANNEL_1, requested);
        if (error != ESP_OK) {
            printf("[RELAY] ERROR: unable to set Channel 1: %s (0x%x)\n",
                   esp_err_to_name(error), (unsigned int)error);
            return 1;
        }
        printf("[RELAY] Channel 1 is now %s\n", requested == GREENHOUSE_RELAY_ON ? "ON" : "OFF");
        printf("[RELAY] GPIO%d output: %s\n", (int)RELAY_CHANNEL_1_GPIO,
               requested == GREENHOUSE_RELAY_ON ? "LOW (active)" : "HIGH (inactive)");
        return 0;
    }

    if (strcmp(argv[1], "status") == 0) {
        greenhouse_relay_state_t state = GREENHOUSE_RELAY_OFF;
        const esp_err_t error = greenhouse_relay_get_state(GREENHOUSE_RELAY_CHANNEL_1, &state);
        if (error != ESP_OK) {
            printf("[RELAY] Channel 1 state unavailable: %s (0x%x)\n",
                   esp_err_to_name(error), (unsigned int)error);
            return 1;
        }
        const int physical_level = gpio_get_level(RELAY_CHANNEL_1_GPIO);
        printf("[RELAY] Channel 1 commanded state: %s\n",
               state == GREENHOUSE_RELAY_ON ? "ON" : "OFF");
        printf("[RELAY] GPIO%d physical readback: %s (%d)\n",
               (int)RELAY_CHANNEL_1_GPIO,
               physical_level == 0 ? "LOW" : "HIGH", physical_level);
        return 0;
    }

    printf("[RELAY] Unknown command: %s\n", argv[1]);
    print_command_help();
    return 1;
}

esp_err_t greenhouse_relay_console_start(void)
{
    if (s_console_started) return ESP_OK;

    /* esp_console_new_repl_uart() initializes the console core itself. */
    esp_console_repl_t *repl = NULL;
    esp_console_dev_uart_config_t uart_config = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_config.prompt = "greenhouse> ";

    esp_err_t error = esp_console_new_repl_uart(&uart_config, &repl_config, &repl);
    if (error != ESP_OK) return error;

    const esp_console_cmd_t command = {
        .command = "relay",
        .help = "Control the four-channel relay board (Channel 1 wired)",
        .hint = "[on|off|toggle|status|help]",
        .func = relay_command,
    };
    error = esp_console_cmd_register(&command);
    if (error != ESP_OK) {
        (void)repl->del(repl);
        return error;
    }
    error = esp_console_start_repl(repl);
    if (error != ESP_OK) {
        (void)esp_console_cmd_deregister("relay");
        (void)repl->del(repl);
        return error;
    }

    s_console_started = true;
    ESP_LOGI(TAG, "Serial command interface ready; type 'relay help'");
    return ESP_OK;
}
