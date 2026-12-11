idf_component_register(
    SRCS
        "greenhouse_telemetry.c"
        "greenhouse_telemetry_protocol.c"
    INCLUDE_DIRS "include"
    REQUIRES greenhouse_mqtt greenhouse_time freertos cjson
)
