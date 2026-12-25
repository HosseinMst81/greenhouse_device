#include "greenhouse_am2301.h"

#include <stdbool.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/rmt_common.h"
#include "driver/rmt_rx.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "sdkconfig.h"

#define AM2301_RMT_RESOLUTION_HZ 1000000U
#define AM2301_RMT_SYMBOL_CAPACITY 48U
#define AM2301_PULSE_CAPACITY (AM2301_RMT_SYMBOL_CAPACITY * 2U)
#define AM2301_START_LOW_US 1200U
#define AM2301_RX_TIMEOUT_MS 30U

static const char *TAG = "GREENHOUSE_AM2301";

static rmt_channel_handle_t s_rx_channel;
static QueueHandle_t s_rx_queue;
static rmt_symbol_word_t s_rmt_symbols[AM2301_RMT_SYMBOL_CAPACITY];
static bool s_initialized;

static bool am2301_rx_done_callback(rmt_channel_handle_t channel,
                                    const rmt_rx_done_event_data_t *event_data,
                                    void *user_context)
{
    (void)channel;
    QueueHandle_t queue = (QueueHandle_t)user_context;
    BaseType_t higher_priority_task_woken = pdFALSE;
    if (queue != NULL && event_data != NULL) {
        (void)xQueueSendFromISR(queue, event_data, &higher_priority_task_woken);
    }
    return higher_priority_task_woken == pdTRUE;
}

esp_err_t greenhouse_am2301_init(void)
{
    if (s_initialized) return ESP_OK;

    const gpio_num_t data_gpio = (gpio_num_t)CONFIG_GREENHOUSE_AM2301_DATA_GPIO;
    if (!GPIO_IS_VALID_GPIO(data_gpio) || !GPIO_IS_VALID_OUTPUT_GPIO(data_gpio)) {
        ESP_LOGE(TAG, "Configured AM2301 GPIO%d cannot drive the open-drain start pulse",
                 (int)data_gpio);
        return ESP_ERR_INVALID_ARG;
    }

    const gpio_config_t io_config = {
        .pin_bit_mask = 1ULL << data_gpio,
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t error = gpio_config(&io_config);
    if (error != ESP_OK) return error;
    error = gpio_set_level(data_gpio, 1);
    if (error != ESP_OK) return error;
    const int idle_level = gpio_get_level(data_gpio);
    ESP_LOGI(TAG, "AM2301 DATA idle level on GPIO%d: %d", (int)data_gpio, idle_level);

    const rmt_rx_channel_config_t rx_config = {
        .gpio_num = data_gpio,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = AM2301_RMT_RESOLUTION_HZ,
        .mem_block_symbols = 64,
    };
    error = rmt_new_rx_channel(&rx_config, &s_rx_channel);
    if (error != ESP_OK) return error;

    s_rx_queue = xQueueCreate(1, sizeof(rmt_rx_done_event_data_t));
    if (s_rx_queue == NULL) {
        (void)rmt_del_channel(s_rx_channel);
        s_rx_channel = NULL;
        return ESP_ERR_NO_MEM;
    }

    const rmt_rx_event_callbacks_t callbacks = {
        .on_recv_done = am2301_rx_done_callback,
    };
    error = rmt_rx_register_event_callbacks(s_rx_channel, &callbacks, s_rx_queue);
    if (error == ESP_OK) error = rmt_enable(s_rx_channel);
    if (error != ESP_OK) {
        vQueueDelete(s_rx_queue);
        s_rx_queue = NULL;
        (void)rmt_del_channel(s_rx_channel);
        s_rx_channel = NULL;
        return error;
    }

    s_initialized = true;
    ESP_LOGI(TAG, "AM2301/DHT21 initialized on GPIO%d (RMT resolution=%u Hz)",
             (int)data_gpio, (unsigned int)AM2301_RMT_RESOLUTION_HZ);
    ESP_LOGW(TAG, "Use a 3.3 V sensor supply and an external 4.7-10 kOhm DATA pull-up if the sensor board has none");
    return ESP_OK;
}

esp_err_t greenhouse_am2301_read(double *temperature_c, double *humidity_percent)
{
    if (temperature_c == NULL || humidity_percent == NULL) return ESP_ERR_INVALID_ARG;
    if (!s_initialized) return ESP_ERR_INVALID_STATE;

    const gpio_num_t data_gpio = (gpio_num_t)CONFIG_GREENHOUSE_AM2301_DATA_GPIO;
    const rmt_receive_config_t receive_config = {
        .signal_range_min_ns = 1000,
        .signal_range_max_ns = 10000000,
    };
    rmt_rx_done_event_data_t receive_event = {0};
    greenhouse_am2301_pulse_t pulses[AM2301_PULSE_CAPACITY];
    size_t pulse_count = 0;

    (void)xQueueReset(s_rx_queue);
    memset(s_rmt_symbols, 0, sizeof(s_rmt_symbols));

    esp_err_t error = gpio_set_level(data_gpio, 0);
    if (error != ESP_OK) return error;
    esp_rom_delay_us(AM2301_START_LOW_US);

    error = rmt_receive(s_rx_channel, s_rmt_symbols, sizeof(s_rmt_symbols),
                        &receive_config);
    if (error != ESP_OK) {
        (void)gpio_set_level(data_gpio, 1);
        return error;
    }

    /* Release the open-drain line; the sensor now owns the response. */
    error = gpio_set_level(data_gpio, 1);
    if (error != ESP_OK) return error;

    if (xQueueReceive(s_rx_queue, &receive_event,
                      pdMS_TO_TICKS(AM2301_RX_TIMEOUT_MS)) != pdTRUE) {
        ESP_LOGW(TAG, "AM2301 response timed out on GPIO%d; check DATA wiring and pull-up",
                 (int)data_gpio);
        return ESP_ERR_TIMEOUT;
    }

    const size_t symbol_count = receive_event.num_symbols;
    if (receive_event.received_symbols == NULL || symbol_count == 0U ||
        symbol_count > AM2301_RMT_SYMBOL_CAPACITY) {
        ESP_LOGW(TAG, "AM2301 capture returned no usable symbols (count=%u buffer=%s GPIO level=%d)",
                 (unsigned int)symbol_count,
                 receive_event.received_symbols == NULL ? "null" : "present",
                 gpio_get_level(data_gpio));
        return ESP_ERR_INVALID_RESPONSE;
    }

    if (symbol_count == 1U) {
        const rmt_symbol_word_t *first = receive_event.received_symbols;
        ESP_LOGW(TAG, "AM2301 short capture: duration0=%u level0=%u duration1=%u level1=%u GPIO level=%d",
                 (unsigned int)first[0].duration0, (unsigned int)first[0].level0,
                 (unsigned int)first[0].duration1, (unsigned int)first[0].level1,
                 gpio_get_level(data_gpio));
    }

    for (size_t index = 0; index < symbol_count; ++index) {
        const rmt_symbol_word_t *symbol = &receive_event.received_symbols[index];
        if (symbol->duration0 > 0U && pulse_count < AM2301_PULSE_CAPACITY) {
            pulses[pulse_count++] = (greenhouse_am2301_pulse_t){
                .duration_us = symbol->duration0,
                .level = symbol->level0,
            };
        }
        if (symbol->duration1 > 0U && pulse_count < AM2301_PULSE_CAPACITY) {
            pulses[pulse_count++] = (greenhouse_am2301_pulse_t){
                .duration_us = symbol->duration1,
                .level = symbol->level1,
            };
        }
    }

    error = greenhouse_am2301_decode_pulses(pulses, pulse_count,
                                             temperature_c, humidity_percent);
    if (error != ESP_OK) {
        ESP_LOGW(TAG, "AM2301 frame rejected on GPIO%d (symbols=%u pulses=%u): %s",
                 (int)data_gpio, (unsigned int)symbol_count,
                 (unsigned int)pulse_count, esp_err_to_name(error));
    }
    return error;
}
