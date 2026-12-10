#include "project_wifi.h"
#include "project_provisioning.h"
#include "project_config.h"
#include <string.h>
#include <stdatomic.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

static const char *TAG = "wifi";
static EventGroupHandle_t s_events;
static esp_timer_handle_t s_retry_timer;
static atomic_bool s_connected;
static bool s_started;

static void wifi_retry(void *context)
{
    (void)context;
    if (!project_provisioning_is_active())
    {
        esp_err_t err = esp_wifi_connect();
        if (err != ESP_OK)
        {
            ESP_LOGW(TAG, "Reconnect failed: %s", esp_err_to_name(err));
            esp_timer_start_once(s_retry_timer, 5000000);
        }
    }
}

static void wifi_event_handler(void *context, esp_event_base_t base,
                              int32_t id, void *data)
{
    (void)context;
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP)
    {
        const ip_event_got_ip_t *event = data;
        atomic_store(&s_connected, true);
        xEventGroupSetBits(s_events, BIT0);
        esp_timer_stop(s_retry_timer);
        ESP_LOGI(TAG, "Connected, IP " IPSTR, IP2STR(&event->ip_info.ip));
        esp_netif_sntp_start();
    }
    else if ((base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) ||
             (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP))
    {
        atomic_store(&s_connected, false);
        xEventGroupClearBits(s_events, BIT0);
        /* 配网中的连接/重试由管理器负责，避免与其状态机竞争。 */
        if (!project_provisioning_is_active())
        {
            esp_timer_stop(s_retry_timer);
            esp_timer_start_once(s_retry_timer, 5000000);
            ESP_LOGW(TAG, "Disconnected; reconnect in 5 seconds");
        }
    }
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START &&
             !project_provisioning_is_active())
    {
        wifi_retry(NULL);
    }
}

project_status_t project_wifi_start(void)
{
    if (s_started)
    {
        return PROJECT_ERR_INVALID_STATE;
    }
    /* 不自动擦除整个 NVS，以免丢失设备二维码身份。异常由启动入口报告。 */
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "NVS initialization failed: %s", esp_err_to_name(err));
        return PROJECT_ERR_IO;
    }
    s_events = xEventGroupCreate();
    if (s_events == NULL)
    {
        return PROJECT_ERR_NO_MEM;
    }
    const esp_timer_create_args_t retry_config = {
        .callback = wifi_retry,
        .name = "wifi_retry",
    };
    /* 这些资源由本组件独占；初始化失败属于启动故障，调用方不原地重试。 */
    if (esp_netif_init() != ESP_OK || esp_event_loop_create_default() != ESP_OK ||
        esp_netif_create_default_wifi_sta() == NULL ||
        esp_timer_create(&retry_config, &s_retry_timer) != ESP_OK)
    {
        return PROJECT_ERR_IO;
    }
    const wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&config) != ESP_OK ||
        esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL) != ESP_OK ||
        esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL) != ESP_OK)
    {
        return PROJECT_ERR_IO;
    }
    esp_sntp_config_t time_config = ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.aliyun.com");
    time_config.start = false;
    if (esp_netif_sntp_init(&time_config) != ESP_OK)
    {
        return PROJECT_ERR_IO;
    }
    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK)
    {
        return PROJECT_ERR_IO;
    }
    wifi_config_t saved = {0};
    char seed_ssid[33] = {0};
    char seed_password[65] = {0};
    if (esp_wifi_get_config(WIFI_IF_STA, &saved) == ESP_OK && saved.sta.ssid[0] == '\0' &&
        project_config_get("wifi_ssid", seed_ssid, sizeof(seed_ssid)) == PROJECT_OK && seed_ssid[0] != '\0' &&
        project_config_get("wifi_password", seed_password, sizeof(seed_password)) == PROJECT_OK)
    {
        memcpy(saved.sta.ssid, seed_ssid, strlen(seed_ssid));
        memcpy(saved.sta.password, seed_password, strlen(seed_password));
        if (esp_wifi_set_config(WIFI_IF_STA, &saved) != ESP_OK ||
            project_config_consume_wifi_seed() != PROJECT_OK)
        {
            return PROJECT_ERR_IO;
        }
        ESP_LOGI(TAG, "Applied USB Wi-Fi configuration; credentials saved to NVS");
    }
    memset(seed_password, 0, sizeof(seed_password));
    project_status_t status = project_provisioning_start();
    if (status != PROJECT_OK)
    {
        return status;
    }
    if (!project_provisioning_is_active() &&
        (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || esp_wifi_start() != ESP_OK))
    {
        return PROJECT_ERR_IO;
    }
    s_started = true;
    return PROJECT_OK;
}

project_status_t project_wifi_wait_connected(uint32_t timeout_ms)
{
    if (!s_started)
    {
        return PROJECT_ERR_INVALID_STATE;
    }
    TickType_t timeout = timeout_ms == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    EventBits_t bits = xEventGroupWaitBits(s_events, BIT0, pdFALSE, pdTRUE, timeout);
    return (bits & BIT0) != 0 ? PROJECT_OK : PROJECT_ERR_TIMEOUT;
}

bool project_wifi_is_connected(void)
{
    return atomic_load(&s_connected);
}

project_status_t project_wifi_reset_credentials(void)
{
    if (!s_started || project_provisioning_is_active())
    {
        return PROJECT_ERR_INVALID_STATE;
    }
    if (esp_wifi_restore() != ESP_OK)
    {
        return PROJECT_ERR_IO;
    }
    esp_restart();
    return PROJECT_OK;
}
