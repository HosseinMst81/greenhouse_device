#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "greenhouse_am2301.h"
#include "greenhouse_ds18b20.h"
#include "greenhouse_sensor_provider.h"

static esp_err_t s_am2301_init_error;
static esp_err_t s_am2301_read_error;
static esp_err_t s_ds18b20_init_error;
static esp_err_t s_ds18b20_read_error;
static size_t s_probe_count;
static esp_err_t s_probe_status;
static double s_temperature_c = 21.75;
static double s_humidity_percent = 62.5;
static float s_probe_temperature_c = 18.25f;

esp_err_t greenhouse_am2301_init(void)
{
    return s_am2301_init_error;
}

esp_err_t greenhouse_am2301_read(double *temperature_c, double *humidity_percent)
{
    if (s_am2301_read_error != ESP_OK) return s_am2301_read_error;
    *temperature_c = s_temperature_c;
    *humidity_percent = s_humidity_percent;
    return ESP_OK;
}

esp_err_t greenhouse_ds18b20_init(gpio_num_t data_gpio,
                                  greenhouse_ds18b20_handle_t *out_handle)
{
    assert(data_gpio == 32);
    if (s_ds18b20_init_error != ESP_OK) return s_ds18b20_init_error;
    *out_handle = (greenhouse_ds18b20_handle_t)(uintptr_t)1U;
    return ESP_OK;
}

esp_err_t greenhouse_ds18b20_read_all(greenhouse_ds18b20_handle_t handle,
                                      greenhouse_ds18b20_reading_t *readings,
                                      size_t capacity,
                                      size_t *out_reading_count)
{
    assert(handle != NULL);
    if (s_ds18b20_read_error != ESP_OK) return s_ds18b20_read_error;
    assert(capacity >= s_probe_count);
    *out_reading_count = s_probe_count;
    for (size_t index = 0; index < s_probe_count; ++index) {
        readings[index] = (greenhouse_ds18b20_reading_t){
            .rom_address = 0x2800000000000000ULL + index,
            .temperature_c = s_probe_temperature_c + (float)index,
            .status = s_probe_status,
        };
    }
    return ESP_OK;
}

static void reset_fakes(void)
{
    s_am2301_init_error = ESP_OK;
    s_am2301_read_error = ESP_OK;
    s_ds18b20_init_error = ESP_OK;
    s_ds18b20_read_error = ESP_ERR_NOT_FOUND;
    s_probe_count = 0;
    s_probe_status = ESP_OK;
    s_probe_temperature_c = 18.25f;
}

static const greenhouse_sensor_provider_t *initialize_provider(void)
{
    assert(greenhouse_am2301_sensor_provider_init() == ESP_OK);
    const greenhouse_sensor_provider_t *provider = greenhouse_sensor_provider_get();
    assert(provider != NULL);
    assert(!provider->simulated);
    return provider;
}

static void test_ds18b20_bus_failure_keeps_am2301_available(void)
{
    reset_fakes();
    s_ds18b20_init_error = ESP_FAIL;
    const greenhouse_sensor_provider_t *provider = initialize_provider();
    greenhouse_sensor_batch_t batch = {0};
    assert(provider->read_batch(provider->context, &batch) == ESP_OK);
    assert(batch.count == 2U);
    assert(greenhouse_sensor_batch_is_complete_and_valid(&batch));
}

static void test_one_valid_probe_is_added_to_the_batch(void)
{
    reset_fakes();
    s_ds18b20_read_error = ESP_OK;
    s_probe_count = 1U;
    const greenhouse_sensor_provider_t *provider = initialize_provider();
    greenhouse_sensor_batch_t batch = {0};
    assert(provider->read_batch(provider->context, &batch) == ESP_OK);
    assert(batch.count == 3U);
    assert(strcmp(batch.readings[2].metric, "temp_probe_1") == 0);
    assert(batch.readings[2].unit != NULL && strcmp(batch.readings[2].unit, "celsius") == 0);
    assert(batch.readings[2].value == 18.25);
    assert(greenhouse_sensor_batch_is_complete_and_valid(&batch));
}

static void test_missing_ambiguous_or_invalid_probe_does_not_drop_ambient_batch(void)
{
    const greenhouse_sensor_provider_t *provider;
    greenhouse_sensor_batch_t batch;

    reset_fakes();
    provider = initialize_provider();
    batch = (greenhouse_sensor_batch_t){0};
    assert(provider->read_batch(provider->context, &batch) == ESP_OK);
    assert(batch.count == 2U && greenhouse_sensor_batch_is_complete_and_valid(&batch));

    reset_fakes();
    s_ds18b20_read_error = ESP_OK;
    s_probe_count = 2U;
    provider = initialize_provider();
    batch = (greenhouse_sensor_batch_t){0};
    assert(provider->read_batch(provider->context, &batch) == ESP_OK);
    assert(batch.count == 2U && greenhouse_sensor_batch_is_complete_and_valid(&batch));

    reset_fakes();
    s_ds18b20_read_error = ESP_OK;
    s_probe_count = 1U;
    s_probe_status = ESP_ERR_INVALID_RESPONSE;
    provider = initialize_provider();
    batch = (greenhouse_sensor_batch_t){0};
    assert(provider->read_batch(provider->context, &batch) == ESP_OK);
    assert(batch.count == 2U && greenhouse_sensor_batch_is_complete_and_valid(&batch));

    const float invalid_temperatures[] = {NAN, 85.0f, 126.0f, -56.0f};
    for (size_t index = 0; index < sizeof(invalid_temperatures) / sizeof(invalid_temperatures[0]); ++index) {
        reset_fakes();
        s_ds18b20_read_error = ESP_OK;
        s_probe_count = 1U;
        s_probe_temperature_c = invalid_temperatures[index];
        provider = initialize_provider();
        batch = (greenhouse_sensor_batch_t){0};
        assert(provider->read_batch(provider->context, &batch) == ESP_OK);
        assert(batch.count == 2U && greenhouse_sensor_batch_is_complete_and_valid(&batch));
    }
}

static void test_am2301_remains_required(void)
{
    reset_fakes();
    const greenhouse_sensor_provider_t *provider = initialize_provider();
    s_am2301_read_error = ESP_ERR_TIMEOUT;
    greenhouse_sensor_batch_t batch = {0};
    assert(provider->read_batch(provider->context, &batch) == ESP_ERR_TIMEOUT);
    assert(batch.count == 0U);
}

int main(void)
{
    test_ds18b20_bus_failure_keeps_am2301_available();
    test_one_valid_probe_is_added_to_the_batch();
    test_missing_ambiguous_or_invalid_probe_does_not_drop_ambient_batch();
    test_am2301_remains_required();
    puts("PASS: optional DS18B20 provider initialization, single-probe mapping, missing/ambiguous/invalid fallback and required AM2301 behavior");
    return 0;
}
