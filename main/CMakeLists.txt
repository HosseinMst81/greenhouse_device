idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES
        esp_app_format
        greenhouse_http
        greenhouse_mqtt
        greenhouse_telemetry
        greenhouse_sampling
        greenhouse_time
        greenhouse_wifi
        greenhouse_validation
        greenhouse_gpio_output
        greenhouse_relay
        greenhouse_relay_command
)
