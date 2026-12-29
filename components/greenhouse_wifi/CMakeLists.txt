idf_component_register(
    SRCS
        "greenhouse_wifi.c"
        "greenhouse_wifi_config.c"
    INCLUDE_DIRS "include"
    REQUIRES
        freertos
        esp_wifi
        esp_event
        esp_netif
        nvs_flash
        mdns
)
