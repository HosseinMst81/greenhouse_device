#include "greenhouse_ds18b20.h"

#include <stdbool.h>
#include <math.h>
#include <stdlib.h>

#include "ds18b20.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "onewire_bus.h"
#include "onewire_device.h"

static const char *TAG = "GREENHOUSE_DS18B20";

struct greenhouse_ds18b20_bus {
    gpio_num_t data_gpio;
    onewire_bus_handle_t bus;
    ds18b20_device_handle_t devices[GREENHOUSE_DS18B20_MAX_DEVICES];
    uint64_t addresses[GREENHOUSE_DS18B20_MAX_DEVICES];
    size_t device_count;
    SemaphoreHandle_t mutex;
};

static bool gpio_is_safe_1wire_candidate(gpio_num_t gpio)
{
    if (!GPIO_IS_VALID_OUTPUT_GPIO(gpio)) return false;

    /* Reserve UART0, AM2301, GPIO bench, SPI flash and ESP32 strapping pins. */
    switch (gpio) {
    case GPIO_NUM_0:
    case GPIO_NUM_1:
    case GPIO_NUM_2:
    case GPIO_NUM_3:
    case GPIO_NUM_4:  /* AM2301 DATA is owner-confirmed on this pin. */
    case GPIO_NUM_5:
    case GPIO_NUM_6:
    case GPIO_NUM_7:
    case GPIO_NUM_8:
    case GPIO_NUM_9:
    case GPIO_NUM_10:
    case GPIO_NUM_11:
    case GPIO_NUM_12:
    case GPIO_NUM_13: /* Reserved by the local GPIO output bench profile. */
    case GPIO_NUM_15:
        return false;
    default:
        return true;
    }
}

static void release_devices(greenhouse_ds18b20_handle_t handle)
{
    for (size_t i = 0; i < handle->device_count; ++i) {
        if (handle->devices[i] != NULL) {
            (void)ds18b20_del_device(handle->devices[i]);
            handle->devices[i] = NULL;
        }
        handle->addresses[i] = 0;
    }
    handle->device_count = 0;
}

esp_err_t greenhouse_ds18b20_init(gpio_num_t data_gpio,
                                  greenhouse_ds18b20_handle_t *out_handle)
{
    if (out_handle == NULL || !gpio_is_safe_1wire_candidate(data_gpio)) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_handle = NULL;

    greenhouse_ds18b20_handle_t handle = calloc(1, sizeof(*handle));
    if (handle == NULL) return ESP_ERR_NO_MEM;

    handle->data_gpio = data_gpio;
    handle->mutex = xSemaphoreCreateMutex();
    if (handle->mutex == NULL) {
        free(handle);
        return ESP_ERR_NO_MEM;
    }

    const onewire_bus_config_t bus_config = {
        .bus_gpio_num = data_gpio,
        .flags = {.en_pull_up = true},
    };
    const onewire_bus_rmt_config_t rmt_config = {
        .max_rx_bytes = 10,
    };

    esp_err_t error = onewire_new_bus_rmt(&bus_config, &rmt_config, &handle->bus);
    if (error != ESP_OK) {
        vSemaphoreDelete(handle->mutex);
        free(handle);
        ESP_LOGE(TAG, "1-Wire RMT bus initialization failed on GPIO%d: %s",
                 (int)data_gpio, esp_err_to_name(error));
        return error;
    }

    ESP_LOGI(TAG, "DS18B20 1-Wire bus initialized on GPIO%d (RMT backend)",
             (int)data_gpio);
    *out_handle = handle;
    return ESP_OK;
}

/* Caller must hold handle->mutex for the complete discovery/read transaction. */
static esp_err_t discover_locked(greenhouse_ds18b20_handle_t handle,
                                 size_t *out_device_count)
{
    *out_device_count = 0;
    release_devices(handle);

    onewire_device_iter_handle_t iterator = NULL;
    esp_err_t error = onewire_new_device_iter(handle->bus, &iterator);
    if (error != ESP_OK) return error;

    esp_err_t search_error = ESP_OK;
    onewire_device_t device = {0};
    while ((search_error = onewire_device_iter_get_next(iterator, &device)) == ESP_OK) {
        /* DS18B20 family code is 0x28 (least-significant ROM byte). */
        if ((uint8_t)(device.address & 0xFFU) != 0x28U) continue;
        if (handle->device_count >= GREENHOUSE_DS18B20_MAX_DEVICES) {
            search_error = ESP_ERR_INVALID_SIZE;
            break;
        }

        const ds18b20_config_t config = {};
        ds18b20_device_handle_t sensor = NULL;
        error = ds18b20_new_device_from_enumeration(&device, &config, &sensor);
        if (error != ESP_OK) {
            search_error = error;
            break;
        }

        onewire_device_address_t address = 0;
        error = ds18b20_get_device_address(sensor, &address);
        if (error != ESP_OK) {
            (void)ds18b20_del_device(sensor);
            search_error = error;
            break;
        }

        const size_t index = handle->device_count++;
        handle->devices[index] = sensor;
        handle->addresses[index] = address;
        ESP_LOGI(TAG, "Discovered DS18B20[%u] ROM=%016llX",
                 (unsigned int)index, (unsigned long long)address);
    }

    const esp_err_t iterator_error = onewire_del_device_iter(iterator);
    if (search_error == ESP_ERR_NOT_FOUND) search_error = ESP_OK;
    if (search_error == ESP_OK && iterator_error != ESP_OK) search_error = iterator_error;
    if (search_error != ESP_OK) release_devices(handle);

    *out_device_count = handle->device_count;
    if (search_error == ESP_OK && handle->device_count == 0U) return ESP_ERR_NOT_FOUND;
    return search_error;
}

esp_err_t greenhouse_ds18b20_discover(greenhouse_ds18b20_handle_t handle,
                                      size_t *out_device_count)
{
    if (handle == NULL || out_device_count == NULL) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    const esp_err_t error = discover_locked(handle, out_device_count);
    xSemaphoreGive(handle->mutex);
    return error;
}

esp_err_t greenhouse_ds18b20_read_all(greenhouse_ds18b20_handle_t handle,
                                      greenhouse_ds18b20_reading_t *readings,
                                      size_t capacity,
                                      size_t *out_reading_count)
{
    if (handle == NULL || readings == NULL || out_reading_count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_reading_count = 0;

    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    size_t discovered = 0;
    esp_err_t error = discover_locked(handle, &discovered);
    if (error != ESP_OK) {
        xSemaphoreGive(handle->mutex);
        return error;
    }
    if (capacity < discovered) {
        xSemaphoreGive(handle->mutex);
        return ESP_ERR_INVALID_SIZE;
    }

    error = ds18b20_trigger_temperature_conversion_for_all(handle->bus);
    if (error != ESP_OK) {
        xSemaphoreGive(handle->mutex);
        return error;
    }

    for (size_t i = 0; i < discovered; ++i) {
        readings[i].rom_address = handle->addresses[i];
        readings[i].temperature_c = NAN;
        readings[i].status = ds18b20_get_temperature(handle->devices[i],
                                                     &readings[i].temperature_c);
        if (readings[i].status == ESP_OK &&
            (!isfinite(readings[i].temperature_c) ||
             readings[i].temperature_c < -55.0f ||
             readings[i].temperature_c > 125.0f)) {
            readings[i].temperature_c = NAN;
            readings[i].status = ESP_ERR_INVALID_RESPONSE;
        }
    }

    *out_reading_count = discovered;
    xSemaphoreGive(handle->mutex);
    return ESP_OK;
}

esp_err_t greenhouse_ds18b20_deinit(greenhouse_ds18b20_handle_t handle)
{
    if (handle == NULL) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    release_devices(handle);
    const esp_err_t error = onewire_bus_del(handle->bus);
    handle->bus = NULL;
    xSemaphoreGive(handle->mutex);
    vSemaphoreDelete(handle->mutex);
    free(handle);
    return error;
}
