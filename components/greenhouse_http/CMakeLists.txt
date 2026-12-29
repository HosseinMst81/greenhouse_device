idf_component_register(
    SRCS "greenhouse_http.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_http_client greenhouse_wifi
)
