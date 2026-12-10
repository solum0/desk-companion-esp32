set(srcs
    "src/esp_xiaozhi_keystore.c"
    "src/esp_xiaozhi_info.c"
    "src/esp_xiaozhi_board.c"
    "src/esp_xiaozhi_payload.c"
    "src/esp_xiaozhi_mqtt.c"
    "src/esp_xiaozhi_websocket.c"
    "src/esp_xiaozhi_send_trace.c"
    "src/esp_xiaozhi_ws_coalesce.c"
    "src/esp_xiaozhi_transport.c"
    "src/esp_xiaozhi_hybrid.c"
    "src/esp_xiaozhi_mcp.c"
    "src/esp_xiaozhi_chat.c"
    "src/esp_xiaozhi_vision.c"
    "src/esp_xiaozhi_video.c"
    "src/esp_xiaozhi_camera.c"
)

idf_component_register(
    SRCS "${srcs}"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src/priv_include"
    PRIV_REQUIRES  esp_common nvs_flash app_update spi_flash cjson mbedtls mqtt esp_http_client mcp-c-sdk esp_websocket_client tcp_transport esp_timer lwip freertos heap
)

# 只挂接公开发送函数，不复制托管组件，也不读取 WebSocket 私有句柄。
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_transport_ws_send_raw")
if(CONFIG_ESP_XIAOZHI_SEND_TRACE OR CONFIG_ESP_XIAOZHI_WS_COALESCE)
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_transport_write")
endif()
if(CONFIG_ESP_XIAOZHI_SEND_TRACE)
    target_link_options(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=esp_websocket_client_send_bin"
        "-Wl,--wrap=xQueueTakeMutexRecursive"
        "-Wl,--wrap=esp_transport_poll_write")
endif()
