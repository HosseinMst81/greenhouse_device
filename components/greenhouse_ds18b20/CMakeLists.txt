idf_component_register(
    SRCS "greenhouse_ds18b20.c"
    INCLUDE_DIRS "include"
    REQUIRES ds18b20 onewire_bus esp_driver_gpio freertos
)
