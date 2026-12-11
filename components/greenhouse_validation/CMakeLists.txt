idf_component_register(
    SRCS
        "greenhouse_validation.c"
        "greenhouse_validation_protocol.c"
    INCLUDE_DIRS "include"
    REQUIRES greenhouse_mqtt greenhouse_time
)
