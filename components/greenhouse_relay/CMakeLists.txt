idf_component_register(
    SRCS "greenhouse_relay.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_driver_gpio console esp_rom freertos
)
