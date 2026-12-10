#include "project_config.h"
#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include "esp_mac.h"
#include "nvs_flash.h"
#include "nvs.h"

static project_status_t config_open(nvs_handle_t *handle, bool write)
{
    if (nvs_flash_init_partition("device_cfg") != ESP_OK ||
        nvs_open_from_partition("device_cfg", "device", write ? NVS_READWRITE : NVS_READONLY, handle) != ESP_OK)
    {
        return PROJECT_ERR_IO;
    }
    uint8_t mac[6];
    char actual[13];
    char configured[13];
    size_t length = sizeof(configured);
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK)
    {
        nvs_close(*handle);
        return PROJECT_ERR_IO;
    }
    snprintf(actual, sizeof(actual), "%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    /* 防止把一块板子的密码配置误烧到另一块板子。 */
    if (nvs_get_str(*handle, "mac", configured, &length) != ESP_OK || strcmp(actual, configured) != 0)
    {
        nvs_close(*handle);
        return PROJECT_ERR_INVALID_STATE;
    }
    return PROJECT_OK;
}

project_status_t project_config_get(const char *key, char *output, size_t capacity)
{
    if (key == NULL || output == NULL || capacity == 0)
    {
        return PROJECT_ERR_INVALID_ARG;
    }
    output[0] = '\0';
    nvs_handle_t handle;
    project_status_t status = config_open(&handle, false);
    if (status != PROJECT_OK)
    {
        return status;
    }
    esp_err_t error = nvs_get_str(handle, key, output, &capacity);
    nvs_close(handle);
    return error == ESP_OK ? PROJECT_OK : PROJECT_ERR_IO;
}

project_status_t project_config_consume_wifi_seed(void)
{
    nvs_handle_t handle;
    project_status_t status = config_open(&handle, true);
    if (status != PROJECT_OK)
    {
        return status;
    }
    /* Wi-Fi 已保存到默认NVS后移除种子，换网时仍可正常进入BLE配网。 */
    esp_err_t error = nvs_erase_key(handle, "wifi_ssid");
    if (error == ESP_OK || error == ESP_ERR_NVS_NOT_FOUND)
    {
        error = nvs_erase_key(handle, "wifi_password");
    }
    if (error == ESP_OK || error == ESP_ERR_NVS_NOT_FOUND)
    {
        error = nvs_commit(handle);
    }
    nvs_close(handle);
    return error == ESP_OK ? PROJECT_OK : PROJECT_ERR_IO;
}
