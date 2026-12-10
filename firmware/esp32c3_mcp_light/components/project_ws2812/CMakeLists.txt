idf_component_register(SRCS "port/ws2812_idf.c" INCLUDE_DIRS "include"
    REQUIRES project_common PRIV_REQUIRES espressif__led_strip esp_driver_spi freertos)
