#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_console.h"
#include "greenhouse_relay.h"

static int last_gpio = -1;
static int last_level = -1;
static int readback_override = -1;
static int set_level_calls;
static int gpio_level_history[64];
static int delay_calls;
static uint32_t delayed_ticks;
static uint32_t gpio_settle_delay_us;
static esp_err_t next_set_error;
static gpio_config_t last_config;
static int config_calls;
static esp_console_cmd_t registered_command;
static esp_console_repl_t repl = { .del = NULL };
static int repl_create_calls;
static int command_deregister_calls;
static int repl_delete_calls;
static esp_err_t next_command_register_error;
static esp_err_t next_repl_create_error;
static esp_err_t next_repl_start_error;

esp_err_t gpio_set_level(gpio_num_t gpio, int level)
{
    ++set_level_calls;
    last_gpio = gpio;
    last_level = level;
    assert(set_level_calls <= (int)(sizeof(gpio_level_history) / sizeof(gpio_level_history[0])));
    gpio_level_history[set_level_calls - 1] = level;
    const esp_err_t error = next_set_error;
    next_set_error = ESP_OK;
    return error;
}

void vTaskDelay(uint32_t ticks)
{
    ++delay_calls;
    delayed_ticks += ticks;
}

void esp_rom_delay_us(uint32_t us)
{
    gpio_settle_delay_us += us;
}

esp_err_t gpio_config(const gpio_config_t *config)
{
    ++config_calls;
    last_config = *config;
    return ESP_OK;
}

int gpio_get_level(gpio_num_t gpio)
{
    assert(gpio == GPIO_NUM_16);
    return readback_override >= 0 ? readback_override : last_level;
}

static esp_err_t repl_delete(esp_console_repl_t *handle)
{
    (void)handle;
    ++repl_delete_calls;
    return ESP_OK;
}

esp_err_t esp_console_new_repl_uart(const esp_console_dev_uart_config_t *dev_config,
                                    const esp_console_repl_config_t *repl_config,
                                    esp_console_repl_t **ret_repl)
{
    (void)dev_config;
    ++repl_create_calls;
    assert(repl_config->prompt != NULL);
    const esp_err_t error = next_repl_create_error;
    next_repl_create_error = ESP_OK;
    if (error != ESP_OK) return error;
    repl.del = repl_delete;
    *ret_repl = &repl;
    return ESP_OK;
}

esp_err_t esp_console_cmd_register(const esp_console_cmd_t *command)
{
    registered_command = *command;
    const esp_err_t error = next_command_register_error;
    next_command_register_error = ESP_OK;
    return error;
}

esp_err_t esp_console_cmd_deregister(const char *command)
{
    assert(command != NULL && strcmp(command, "relay") == 0);
    ++command_deregister_calls;
    return ESP_OK;
}

esp_err_t esp_console_start_repl(esp_console_repl_t *handle)
{
    assert(handle == &repl);
    const esp_err_t error = next_repl_start_error;
    next_repl_start_error = ESP_OK;
    return error;
}

int main(void)
{
    assert(greenhouse_relay_init() == ESP_OK);
#if CONFIG_GREENHOUSE_RELAY_STARTUP_TEST
    /* Two inactive initialization writes, three ON/OFF cycles, final OFF. */
    assert(set_level_calls == 9);
    assert(last_gpio == GPIO_NUM_16 && last_level == 1);
    assert(gpio_level_history[0] == 1 && gpio_level_history[1] == 1);
    assert(gpio_level_history[2] == 0 && gpio_level_history[3] == 1);
    assert(gpio_level_history[4] == 0 && gpio_level_history[5] == 1);
    assert(gpio_level_history[6] == 0 && gpio_level_history[7] == 1);
    assert(gpio_level_history[8] == 1);
    assert(delay_calls == 6 && delayed_ticks == 3000);
#else
    /* Normal profile initializes the active-low relay inactive and never clicks it. */
    assert(set_level_calls == 2);
    assert(gpio_level_history[0] == 1 && gpio_level_history[1] == 1);
    assert(delay_calls == 0 && delayed_ticks == 0);
#endif
    assert(config_calls == 1);
    assert(last_config.pin_bit_mask == (1ULL << GPIO_NUM_16));
    assert(last_config.mode == GPIO_MODE_INPUT_OUTPUT);
    assert(last_config.pull_up_en == GPIO_PULLUP_DISABLE);
    assert(last_config.pull_down_en == GPIO_PULLDOWN_DISABLE);

    greenhouse_relay_state_t state = GREENHOUSE_RELAY_ON;
    assert(greenhouse_relay_get_state(GREENHOUSE_RELAY_CHANNEL_1, &state) == ESP_OK);
    assert(state == GREENHOUSE_RELAY_OFF);
#if CONFIG_GREENHOUSE_RELAY_STARTUP_TEST
    assert(gpio_settle_delay_us == 7000);
#else
    assert(gpio_settle_delay_us == 0);
#endif

    assert(greenhouse_relay_set(GREENHOUSE_RELAY_CHANNEL_1, GREENHOUSE_RELAY_ON) == ESP_OK);
    assert(last_gpio == GPIO_NUM_16 && last_level == 0);
    assert(greenhouse_relay_get_state(GREENHOUSE_RELAY_CHANNEL_1, &state) == ESP_OK);
    assert(state == GREENHOUSE_RELAY_ON);

    assert(greenhouse_relay_set(GREENHOUSE_RELAY_CHANNEL_1, GREENHOUSE_RELAY_OFF) == ESP_OK);
    assert(last_gpio == GPIO_NUM_16 && last_level == 1);
    assert(greenhouse_relay_get_state(GREENHOUSE_RELAY_CHANNEL_1, &state) == ESP_OK);
    assert(state == GREENHOUSE_RELAY_OFF);

    assert(greenhouse_relay_set(GREENHOUSE_RELAY_CHANNEL_1, GREENHOUSE_RELAY_ON) == ESP_OK);
    readback_override = 0;
    assert(greenhouse_relay_set(GREENHOUSE_RELAY_CHANNEL_1, GREENHOUSE_RELAY_OFF) == ESP_ERR_INVALID_RESPONSE);
    assert(greenhouse_relay_get_state(GREENHOUSE_RELAY_CHANNEL_1, &state) == ESP_OK);
    assert(state == GREENHOUSE_RELAY_ON);
    readback_override = -1;
    assert(greenhouse_relay_set(GREENHOUSE_RELAY_CHANNEL_1, GREENHOUSE_RELAY_OFF) == ESP_OK);

    const int calls_before_unsupported = set_level_calls;
    assert(greenhouse_relay_set(GREENHOUSE_RELAY_CHANNEL_2, GREENHOUSE_RELAY_ON) == ESP_ERR_NOT_SUPPORTED);
    assert(set_level_calls == calls_before_unsupported);
    assert(greenhouse_relay_set((greenhouse_relay_channel_t)-1, GREENHOUSE_RELAY_ON) == ESP_ERR_INVALID_ARG);
    assert(greenhouse_relay_set(GREENHOUSE_RELAY_CHANNEL_1, (greenhouse_relay_state_t)9) == ESP_ERR_INVALID_ARG);
    assert(greenhouse_relay_get_state(GREENHOUSE_RELAY_CHANNEL_1, NULL) == ESP_ERR_INVALID_ARG);

    next_set_error = ESP_FAIL;
    assert(greenhouse_relay_set(GREENHOUSE_RELAY_CHANNEL_1, GREENHOUSE_RELAY_ON) == ESP_FAIL);
    assert(greenhouse_relay_get_state(GREENHOUSE_RELAY_CHANNEL_1, &state) == ESP_OK);
    assert(state == GREENHOUSE_RELAY_OFF);

    next_command_register_error = ESP_FAIL;
    assert(greenhouse_relay_console_start() == ESP_FAIL);
    assert(repl_create_calls == 1 && repl_delete_calls == 1);

    next_repl_create_error = ESP_FAIL;
    assert(greenhouse_relay_console_start() == ESP_FAIL);
    assert(repl_create_calls == 2);

    next_repl_start_error = ESP_FAIL;
    assert(greenhouse_relay_console_start() == ESP_FAIL);
    assert(repl_create_calls == 3);
    assert(command_deregister_calls == 1 && repl_delete_calls == 2);

    assert(greenhouse_relay_console_start() == ESP_OK);
    assert(repl_create_calls == 4);
    assert(registered_command.command != NULL);
    assert(strcmp(registered_command.command, "relay") == 0);
    char *on_args[] = { "relay", "on" };
    assert(registered_command.func(2, on_args) == 0);
    assert(last_gpio == GPIO_NUM_16 && last_level == 0);
    char *off_args[] = { "relay", "off" };
    assert(registered_command.func(2, off_args) == 0);
    assert(last_gpio == GPIO_NUM_16 && last_level == 1);
    char *status_args[] = { "relay", "status" };
    assert(registered_command.func(2, status_args) == 0);
    char *toggle_args[] = { "relay", "toggle" };
    assert(registered_command.func(2, toggle_args) == 0);
    assert(last_gpio == GPIO_NUM_16 && last_level == 0);
    assert(greenhouse_relay_get_state(GREENHOUSE_RELAY_CHANNEL_1, &state) == ESP_OK);
    assert(state == GREENHOUSE_RELAY_ON);
    assert(registered_command.func(2, toggle_args) == 0);
    assert(last_gpio == GPIO_NUM_16 && last_level == 1);
    assert(greenhouse_relay_get_state(GREENHOUSE_RELAY_CHANNEL_1, &state) == ESP_OK);
    assert(state == GREENHOUSE_RELAY_OFF);
    char *help_args[] = { "relay", "help" };
    assert(registered_command.func(2, help_args) == 0);

    puts("PASS: GPIO16 active-low mapping, safe initialization, optional startup test policy, state/error handling, channel isolation and UART commands");
    return 0;
}
