idf_component_register(
    SRCS
        "app/blink_app.c"
        "service/device_service.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES project_common project_ws2812 project_wifi project_mqtt5 project_mcp
        esp_common freertos
)
