#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    size_t max_cmdline_length;
    size_t max_cmdline_args;
    uint32_t heap_alloc_caps;
    int hint_color;
    int hint_bold;
} esp_console_config_t;

typedef struct {
    uint32_t max_history_len;
    const char *history_save_path;
    uint32_t task_stack_size;
    uint32_t task_priority;
    int task_core_id;
    const char *prompt;
    size_t max_cmdline_length;
    size_t max_cmdline_args;
} esp_console_repl_config_t;

typedef struct {
    int channel;
} esp_console_dev_uart_config_t;

typedef struct esp_console_repl_s {
    esp_err_t (*del)(struct esp_console_repl_s *repl);
} esp_console_repl_t;

typedef struct {
    const char *command;
    const char *help;
    const char *hint;
    int (*func)(int argc, char **argv);
} esp_console_cmd_t;

#define ESP_CONSOLE_CONFIG_DEFAULT() { 256, 32, 0, 39, 0 }
#define ESP_CONSOLE_REPL_CONFIG_DEFAULT() { 32, NULL, 4096, 2, -1, NULL, 0, 0 }
#define ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT() { 0 }

esp_err_t esp_console_init(const esp_console_config_t *config);
esp_err_t esp_console_deinit(void);
esp_err_t esp_console_new_repl_uart(const esp_console_dev_uart_config_t *dev_config,
                                    const esp_console_repl_config_t *repl_config,
                                    esp_console_repl_t **ret_repl);
esp_err_t esp_console_cmd_register(const esp_console_cmd_t *command);
esp_err_t esp_console_cmd_deregister(const char *command);
esp_err_t esp_console_start_repl(esp_console_repl_t *repl);
