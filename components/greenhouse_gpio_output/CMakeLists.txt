idf_component_register(
    SRCS "greenhouse_gpio_output.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_driver_gpio freertos
)
