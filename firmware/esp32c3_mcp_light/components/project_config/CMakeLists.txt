idf_component_register(SRCS "port/config_idf.c" INCLUDE_DIRS "include"
    REQUIRES project_common PRIV_REQUIRES nvs_flash esp_hw_support)
