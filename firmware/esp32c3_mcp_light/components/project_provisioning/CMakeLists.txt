idf_component_register(SRCS "port/provisioning_idf.c" INCLUDE_DIRS "include"
    REQUIRES project_common PRIV_REQUIRES wifi_provisioning esp_wifi nvs_flash
    esp_event esp_hw_support json)
if(NOT CONFIG_SOC_WIFI_SUPPORTED OR NOT CONFIG_BT_ENABLED OR NOT CONFIG_BT_NIMBLE_ENABLED)
    message(FATAL_ERROR "BLE provisioning requires native Wi-Fi and Bluetooth NimBLE. Enable BT_ENABLED and BT_NIMBLE_ENABLED on ESP32/C3/C6/S3.")
endif()
