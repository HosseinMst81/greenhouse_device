idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES
        greenhouse_http
        greenhouse_mqtt
        greenhouse_telemetry
        greenhouse_sampling
        greenhouse_time
        greenhouse_wifi
        greenhouse_validation
)
