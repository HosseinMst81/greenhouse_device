idf_component_register(
    SRCS
        "greenhouse_sampling.c"
        "greenhouse_sampling_schedule.c"
        "greenhouse_am2301.c"
        "greenhouse_am2301_protocol.c"
        "greenhouse_sensor_batch.c"
        "greenhouse_sensor_provider_simulated.c"
        "greenhouse_sensor_provider_am2301.c"
    INCLUDE_DIRS "include"
    REQUIRES greenhouse_telemetry greenhouse_time greenhouse_ds18b20 esp_driver_gpio esp_driver_rmt freertos
)
