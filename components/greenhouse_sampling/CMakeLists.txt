idf_component_register(
    SRCS
        "greenhouse_sampling.c"
        "greenhouse_sampling_schedule.c"
        "greenhouse_sensor_batch.c"
        "greenhouse_sensor_provider_simulated.c"
    INCLUDE_DIRS "include"
    REQUIRES greenhouse_telemetry greenhouse_time freertos
)
