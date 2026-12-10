# 单一 Impl 组件：器件接口公开，MCU 适配、引脚和原厂句柄保持私有。
idf_component_register(
    SRCS
        "Desk_Companion_board_i2c.c"
        "Desk_Companion_pca9557_board.c"
        "Desk_Companion_sw1.c"
        "Desk_Companion_st7789p3.c"
        "Desk_Companion_cst816d.c"
        "Desk_Companion_sd_card.c"
        "Desk_Companion_ns4168.c"
        "Desk_Companion_lmd2718.c"
        "Desk_Companion_ws2812b.c"
        "Desk_Companion_qmi8658a.c"
        "Desk_Companion_aht20.c"
        "Desk_Companion_ov3660.c"
        "Desk_Companion_core_gpio.c"
        "Desk_Companion_core_i2c.c"
        "Desk_Companion_core_i2s.c"
        "Desk_Companion_network_esp32.c"
        "desk_companion_reminder_port_esp32.c"
        "desk_companion_expression_assets_port_esp32.c"
        "Desk_Companion_xiaozhi_identity_esp32.c"
        "Desk_Companion_afe_esp32.c"
        "Desk_Companion_voice_memory_esp32.c"
        "Desk_Companion_graphics_esp32.c"
        "desk_companion_diagnostics_port_esp32.c"
        "desk_companion_ota_port_esp32.c"
    INCLUDE_DIRS "."
    PRIV_INCLUDE_DIRS "private"
    LDFRAGMENTS "Desk_Companion_afe_memory.lf"
    PRIV_REQUIRES
        esp_driver_gpio esp_driver_i2c esp_driver_i2s esp_driver_spi esp_driver_sdmmc
        esp_lcd fatfs sdmmc freertos log nvs_flash esp_netif esp_event esp_wifi esp_timer esp_partition
        wifi_provisioning esp_hw_support heap
        app_update esp_http_client mbedtls json
        espressif__esp-sr
        espressif__button espressif__led_strip espressif__esp32-camera
        espressif__esp_lcd_touch_cst816s espressif__esp_lvgl_port
        esp-idf-lib__pca9557 esp-idf-lib__i2cdev
)

set_source_files_properties("desk_companion_diagnostics_port_esp32.c"
    PROPERTIES COMPILE_OPTIONS "-Os")

if(DESK_SELF_TEST_SCREEN_CAPTURE)
    set_property(SOURCE "Desk_Companion_graphics_esp32.c" APPEND PROPERTY
        COMPILE_DEFINITIONS DESK_SELF_TEST_SCREEN_CAPTURE=1)
endif()
