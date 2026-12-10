idf_component_register(SRCS "port/wifi_idf.c" INCLUDE_DIRS "include"
    REQUIRES project_common PRIV_REQUIRES project_config project_provisioning esp_wifi esp_netif
    esp_event nvs_flash esp_timer freertos)
