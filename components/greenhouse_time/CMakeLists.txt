idf_component_register(
    SRCS
        "greenhouse_time.c"
        "greenhouse_time_format.c"
        "greenhouse_time_retry.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_netif freertos
)
