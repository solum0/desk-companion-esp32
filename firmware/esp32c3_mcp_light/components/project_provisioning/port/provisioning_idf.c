#include "project_provisioning.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "cJSON.h"
#include "wifi_provisioning/manager.h"
#include "wifi_provisioning/scheme_ble.h"

static const char *TAG = "ble_provisioning";
static atomic_bool s_active;
static bool s_started;
/* PoP 在管理器关闭前必须保持有效，保存在 NVS 后可制作固定设备标签。 */
static char s_pop[17];

static esp_err_t provisioning_load_pop(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("prov_identity", NVS_READWRITE, &handle);
    if (err != ESP_OK)
    {
        return err;
    }
    size_t length = sizeof(s_pop);
    err = nvs_get_str(handle, "pop", s_pop, &length);
    if (err == ESP_ERR_NVS_NOT_FOUND)
    {
        uint8_t random[8];
        esp_fill_random(random, sizeof(random));
        for (size_t i = 0; i < sizeof(random); ++i)
        {
            snprintf(s_pop + i * 2, 3, "%02x", random[i]);
        }
        err = nvs_set_str(handle, "pop", s_pop);
        if (err == ESP_OK)
        {
            err = nvs_commit(handle);
        }
    }
    nvs_close(handle);
    if (err == ESP_OK && (strlen(s_pop) != 16 || strspn(s_pop, "0123456789abcdef") != 16))
    {
        return ESP_ERR_INVALID_STATE;
    }
    return err;
}

static void provisioning_event_handler(void *context, esp_event_base_t base,
                                       int32_t id, void *data)
{
    (void)context;
    (void)base;
    if (id == WIFI_PROV_CRED_RECV)
    {
        ESP_LOGI(TAG, "Received Wi-Fi credentials");
    }
    else if (id == WIFI_PROV_CRED_FAIL)
    {
        const wifi_prov_sta_fail_reason_t *reason = data;
        ESP_LOGW(TAG, "Provisioning failed, reason %d; ready for another attempt",
                 reason != NULL ? (int)*reason : -1);
        esp_err_t err = wifi_prov_mgr_reset_sm_state_on_failure();
        if (err != ESP_OK)
        {
            ESP_LOGE(TAG, "Reset provisioning state: %s", esp_err_to_name(err));
        }
    }
    else if (id == WIFI_PROV_CRED_SUCCESS)
    {
        ESP_LOGI(TAG, "Provisioning succeeded; Wi-Fi credentials saved");
    }
    else if (id == WIFI_PROV_END)
    {
        wifi_prov_mgr_deinit();
        atomic_store(&s_active, false);
        ESP_LOGI(TAG, "BLE provisioning stopped and Bluetooth memory released");
    }
}

project_status_t project_provisioning_start(void)
{
    if (s_started)
    {
        return PROJECT_ERR_INVALID_STATE;
    }
    const wifi_prov_mgr_config_t config = {
        .scheme = wifi_prov_scheme_ble,
        .scheme_event_handler = WIFI_PROV_SCHEME_BLE_EVENT_HANDLER_FREE_BTDM,
        .wifi_prov_conn_cfg.wifi_conn_attempts = 3,
    };
    esp_err_t err = wifi_prov_mgr_init(config);
    if (err != ESP_OK)
    {
        return PROJECT_ERR_IO;
    }
    bool provisioned = false;
    err = wifi_prov_mgr_is_provisioned(&provisioned);
    if (err != ESP_OK || provisioned)
    {
        wifi_prov_mgr_deinit();
        s_started = err == ESP_OK;
        return err == ESP_OK ? PROJECT_OK : PROJECT_ERR_IO;
    }
    err = provisioning_load_pop();
    if (err != ESP_OK)
    {
        wifi_prov_mgr_deinit();
        return PROJECT_ERR_IO;
    }
    uint8_t mac[6];
    err = esp_wifi_get_mac(WIFI_IF_STA, mac);
    if (err != ESP_OK)
    {
        wifi_prov_mgr_deinit();
        return PROJECT_ERR_IO;
    }
    char name[16];
    snprintf(name, sizeof(name), "PROV_%02X%02X%02X", mac[3], mac[4], mac[5]);
    cJSON *payload = cJSON_CreateObject();
    if (payload == NULL)
    {
        wifi_prov_mgr_deinit();
        return PROJECT_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(payload, "ver", "v1");
    cJSON_AddStringToObject(payload, "name", name);
    cJSON_AddStringToObject(payload, "pop", s_pop);
    cJSON_AddStringToObject(payload, "transport", "ble");
    char *json = cJSON_PrintUnformatted(payload);
    cJSON_Delete(payload);
    if (json == NULL)
    {
        wifi_prov_mgr_deinit();
        return PROJECT_ERR_NO_MEM;
    }
    err = esp_event_handler_register(WIFI_PROV_EVENT, ESP_EVENT_ANY_ID,
                                     provisioning_event_handler, NULL);
    if (err == ESP_OK)
    {
        atomic_store(&s_active, true);
        err = wifi_prov_mgr_start_provisioning(WIFI_PROV_SECURITY_1, s_pop, name, NULL);
    }
    if (err != ESP_OK)
    {
        atomic_store(&s_active, false);
        esp_event_handler_unregister(WIFI_PROV_EVENT, ESP_EVENT_ANY_ID,
                                     provisioning_event_handler);
        wifi_prov_mgr_deinit();
        cJSON_free(json);
        return PROJECT_ERR_IO;
    }
    s_started = true;
    /* 对 JSON 逐字节 URL 编码，复制网址后网页会显示配网二维码。 */
    printf("\nBLE provisioning QR URL:\nhttps://espressif.github.io/esp-jumpstart/qrcode.html?data=");
    for (const unsigned char *p = (const unsigned char *)json; *p != 0; ++p)
    {
        printf("%%%02X", *p);
    }
    printf("\n\n");
    cJSON_free(json);
    return PROJECT_OK;
}

bool project_provisioning_is_active(void)
{
    return atomic_load(&s_active);
}
