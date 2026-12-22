#include "greenhouse_gpio_output.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "GREENHOUSE_GPIO";
#if CONFIG_GREENHOUSE_GPIO_OUTPUT_ENABLE
static bool s_initialized;

static int output_level(bool enabled)
{
#if CONFIG_GREENHOUSE_GPIO_OUTPUT_ACTIVE_HIGH
    return enabled ? 1 : 0;
#else
    return enabled ? 0 : 1;
#endif
}

static bool gpio_is_safe_output_candidate(gpio_num_t gpio)
{
    if (!GPIO_IS_VALID_OUTPUT_GPIO(gpio)) return false;

    /* Classic ESP32 SPI flash pins and boot-strapping pins are reserved. */
    switch (gpio) {
    case GPIO_NUM_0:
    case GPIO_NUM_1:  /* UART0 TX */
    case GPIO_NUM_2:
    case GPIO_NUM_3:  /* UART0 RX */
    case GPIO_NUM_5:
    case GPIO_NUM_6:
    case GPIO_NUM_7:
    case GPIO_NUM_8:
    case GPIO_NUM_9:
    case GPIO_NUM_10:
    case GPIO_NUM_11:
    case GPIO_NUM_12:
    case GPIO_NUM_15:
        return false;
    default:
        return true;
    }
}
#endif

#if CONFIG_GREENHOUSE_GPIO_OUTPUT_LOCAL_TEST
static void local_test_task(void *argument)
{
    (void)argument;
    for (int cycle = 0; cycle < CONFIG_GREENHOUSE_GPIO_OUTPUT_TEST_CYCLES; ++cycle) {
        esp_err_t error = greenhouse_gpio_output_set(true);
        if (error != ESP_OK) {
            ESP_LOGE(TAG, "Local test stopped while setting ON: %s", esp_err_to_name(error));
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
        error = greenhouse_gpio_output_set(false);
        if (error != ESP_OK) {
            ESP_LOGE(TAG, "Local test stopped while setting OFF: %s", esp_err_to_name(error));
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    const esp_err_t final_off_error = greenhouse_gpio_output_set(false);
    if (final_off_error == ESP_OK) {
        ESP_LOGI(TAG, "Local indicator test completed; output is logically OFF");
    } else {
        ESP_LOGE(TAG, "Local indicator test ended but final OFF command failed: %s",
                 esp_err_to_name(final_off_error));
    }
    vTaskDelete(NULL);
}
#endif

esp_err_t greenhouse_gpio_output_init(void)
{
#if !CONFIG_GREENHOUSE_GPIO_OUTPUT_ENABLE
    ESP_LOGI(TAG, "GPIO output disabled by configuration; no pin was configured");
    return ESP_OK;
#else
    const gpio_num_t gpio = (gpio_num_t)CONFIG_GREENHOUSE_GPIO_OUTPUT_GPIO;
    if (!gpio_is_safe_output_candidate(gpio)) {
        ESP_LOGE(TAG, "GPIO%d is not an allowed output candidate for this ESP32 configuration",
                 (int)gpio);
        return ESP_ERR_INVALID_ARG;
    }

    /* Preload the inactive latch while the pad is still input/high-impedance. */
    esp_err_t error = gpio_set_level(gpio, output_level(false));
    if (error != ESP_OK) return error;

    const gpio_config_t config = {
        .pin_bit_mask = 1ULL << gpio,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    error = gpio_config(&config);
    if (error != ESP_OK) return error;

    s_initialized = true;
    ESP_LOGI(TAG, "GPIO%d initialized logically OFF; polarity=%s",
             (int)gpio,
#if CONFIG_GREENHOUSE_GPIO_OUTPUT_ACTIVE_HIGH
             "active-high"
#else
             "active-low"
#endif
    );

#if CONFIG_GREENHOUSE_GPIO_OUTPUT_LOCAL_TEST
    if (xTaskCreate(local_test_task, "gpio_local_test", 2048, NULL, 2, NULL) != pdPASS) {
        (void)greenhouse_gpio_output_set(false);
        ESP_LOGE(TAG, "Unable to start local GPIO test; output remains OFF");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGW(TAG, "Bounded local GPIO indicator test enabled: cycles=%d; no actuator may be connected",
             CONFIG_GREENHOUSE_GPIO_OUTPUT_TEST_CYCLES);
#endif
    return ESP_OK;
#endif
}

esp_err_t greenhouse_gpio_output_set(bool enabled)
{
#if !CONFIG_GREENHOUSE_GPIO_OUTPUT_ENABLE
    (void)enabled;
    return ESP_ERR_INVALID_STATE;
#else
    if (!s_initialized) return ESP_ERR_INVALID_STATE;
    const gpio_num_t gpio = (gpio_num_t)CONFIG_GREENHOUSE_GPIO_OUTPUT_GPIO;
    const esp_err_t error = gpio_set_level(gpio, output_level(enabled));
    if (error == ESP_OK) {
        ESP_LOGI(TAG, "GPIO%d logical state=%s physical_level=%d",
                 (int)gpio, enabled ? "ON" : "OFF", output_level(enabled));
    }
    return error;
#endif
}
