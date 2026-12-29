set(mqtt_embed_files)
set(mqtt_ca_file "${CMAKE_CURRENT_LIST_DIR}/certs/broker_ca.pem")
if(EXISTS "${mqtt_ca_file}")
    list(APPEND mqtt_embed_files EMBED_TXTFILES "certs/broker_ca.pem")
endif()

idf_component_register(
    SRCS
        "greenhouse_mqtt.c"
        "greenhouse_mqtt_backoff.c"
    INCLUDE_DIRS "include"
    REQUIRES mqtt esp_event esp_netif mbedtls freertos greenhouse_wifi mdns
    ${mqtt_embed_files}
)

if(EXISTS "${mqtt_ca_file}")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE GREENHOUSE_MQTT_CUSTOM_CA_CERT=1)
endif()
