idf_component_register(SRCS "project_mcp.c" "port/mcp_http_idf.c"
    INCLUDE_DIRS "include" REQUIRES project_common
    PRIV_REQUIRES esp_http_server esp_netif esp_timer nvs_flash esp_hw_support)
