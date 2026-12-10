#include <stdio.h>

#include "Desk_Companion_xiaozhi_identity.h"
#include "Desk_Companion_core_status.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "nvs.h"

static const char *TAG = "desk_identity";

desk_companion_status_t desk_companion_xiaozhi_identity_init(void)
{
    /* esp_xiaozhi 0.1.2 把缺失 UUID 当作读取成功，导致 Client-Id 为空。
     * 在私有 SDK 平台适配中补齐其 board/uuid，避免修改 managed_components。
     * OTA token 和 WebSocket 必须使用同一持久化身份；已有 UUID 不覆盖。
     */
    nvs_handle_t store;
    esp_err_t error = nvs_open("board", NVS_READWRITE, &store);
    if (error != ESP_OK)
    {
        ESP_LOGE(TAG, "Identity store open failed: %s", esp_err_to_name(error));
        return core_status_from_esp(error);
    }

    char client_id[37] = {0};
    size_t length = sizeof(client_id);
    error = nvs_get_str(store, "uuid", client_id, &length);
    if (error == ESP_ERR_NVS_NOT_FOUND || (error == ESP_OK && client_id[0] == '\0'))
    {
        uint8_t uuid[16];
        esp_fill_random(uuid, sizeof(uuid));
        uuid[6] = (uuid[6] & 0x0F) | 0x40;
        uuid[8] = (uuid[8] & 0x3F) | 0x80;
        snprintf(client_id, sizeof(client_id),
                 "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                 uuid[0], uuid[1], uuid[2], uuid[3], uuid[4], uuid[5],
                 uuid[6], uuid[7], uuid[8], uuid[9], uuid[10], uuid[11],
                 uuid[12], uuid[13], uuid[14], uuid[15]);
        error = nvs_set_str(store, "uuid", client_id);
        if (error == ESP_OK)
        {
            error = nvs_commit(store);
        }
        if (error == ESP_OK)
        {
            ESP_LOGI(TAG, "Generated and saved Xiaozhi Client-Id");
        }
    }
    nvs_close(store);
    if (error != ESP_OK)
    {
        ESP_LOGE(TAG, "Identity load/save failed: %s", esp_err_to_name(error));
        return core_status_from_esp(error);
    }

    uint8_t mac[6];
    /* 与 SDK 的 Device-Id 来源一致，便于核对服务端绑定记录。 */
    error = esp_read_mac(mac, ESP_MAC_BASE);
    if (error != ESP_OK)
    {
        ESP_LOGE(TAG, "Device-Id read failed: %s", esp_err_to_name(error));
        return core_status_from_esp(error);
    }
    ESP_LOGI(TAG, "Xiaozhi identity: Device-Id=%02x:%02x:%02x:%02x:%02x:%02x, Client-Id=%s",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], client_id);
    return DESK_COMPANION_STATUS_OK;
}
