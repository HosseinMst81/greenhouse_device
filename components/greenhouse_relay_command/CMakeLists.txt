idf_component_register(
    SRCS "greenhouse_relay_command.c"
    INCLUDE_DIRS "include"
    REQUIRES greenhouse_mqtt greenhouse_relay greenhouse_time greenhouse_http freertos cjson nvs_flash esp_app_format
)
