idf_component_register(
    SRCS
        "greenhouse_telemetry.c"
        "greenhouse_telemetry_ack_gate.c"
        "greenhouse_telemetry_protocol.c"
        "greenhouse_telemetry_delivery_policy.c"
        "greenhouse_telemetry_journal.c"
        "greenhouse_telemetry_queue.c"
    INCLUDE_DIRS "include"
    REQUIRES greenhouse_mqtt greenhouse_time freertos cjson wear_levelling spi_flash
)
