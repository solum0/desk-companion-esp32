idf_component_register(SRCS "port/mqtt5_idf.c" INCLUDE_DIRS "include"
    REQUIRES project_common PRIV_REQUIRES project_config mqtt esp_event esp_hw_support
    mbedtls freertos)
