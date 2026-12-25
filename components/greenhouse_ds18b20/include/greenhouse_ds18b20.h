#pragma once

#include <stddef.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GREENHOUSE_DS18B20_MAX_DEVICES 8U

typedef struct greenhouse_ds18b20_bus *greenhouse_ds18b20_handle_t;

typedef struct {
    uint64_t rom_address;
    float temperature_c;
    esp_err_t status;
} greenhouse_ds18b20_reading_t;

/** Create the RMT-backed 1-Wire bus on a safe, bidirectional GPIO. */
esp_err_t greenhouse_ds18b20_init(gpio_num_t data_gpio,
                                  greenhouse_ds18b20_handle_t *out_handle);

/** Discover DS18B20-family devices and retain their unique 64-bit ROM addresses. */
esp_err_t greenhouse_ds18b20_discover(greenhouse_ds18b20_handle_t handle,
                                      size_t *out_device_count);

/** Trigger one conversion on every discovered device and read each scratchpad. */
esp_err_t greenhouse_ds18b20_read_all(greenhouse_ds18b20_handle_t handle,
                                      greenhouse_ds18b20_reading_t *readings,
                                      size_t capacity,
                                      size_t *out_reading_count);

/** Release all sensor handles, the 1-Wire bus and the wrapper context. */
esp_err_t greenhouse_ds18b20_deinit(greenhouse_ds18b20_handle_t handle);

#ifdef __cplusplus
}
#endif
