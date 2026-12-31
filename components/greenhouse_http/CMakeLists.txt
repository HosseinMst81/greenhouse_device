set(http_embed_files)
set(http_ca_file "${CMAKE_CURRENT_LIST_DIR}/certs/backend_ca.pem")
if(EXISTS "${http_ca_file}")
    list(APPEND http_embed_files EMBED_TXTFILES "certs/backend_ca.pem")
endif()

idf_component_register(
    SRCS "greenhouse_http.c"
    INCLUDE_DIRS "include"
    REQUIRES mbedtls
    PRIV_REQUIRES esp_http_client greenhouse_wifi
    ${http_embed_files}
)

if(EXISTS "${http_ca_file}")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE GREENHOUSE_HTTP_CUSTOM_CA_CERT=1)
endif()
