#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "Desk_Companion_network.h"
#include "Desk_Companion_core_status.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "wifi_provisioning/manager.h"
#include "wifi_provisioning/scheme_ble.h"

static const char *TAG = "desk_network";

#define NETWORK_FALLBACK_STACK_SIZE 6144

static bool s_initialized;
static bool s_wifi_initialized;
static bool s_manager_initialized;
static atomic_bool s_running;
static atomic_bool s_connecting;
static atomic_bool s_ip_ready;
static atomic_bool s_provisioning;
/* 仅首次获取 IP 前启用开机失败兜底，运行中掉线保持普通重连。 */
static atomic_bool s_connected_once;
static atomic_uint s_connection_failures;
static bool s_credentials_backup_pending;
static uint32_t s_ip_address;
static esp_netif_t *s_sta_netif;
static TimerHandle_t s_retry_timer;
static TaskHandle_t s_fallback_task;
/* 与系统级网络初始化同寿命，串行化连接与 Wi-Fi 销毁。 */
static SemaphoreHandle_t s_connect_mutex;
static esp_event_handler_instance_t s_wifi_handler;
static esp_event_handler_instance_t s_ip_handler;
static esp_event_handler_instance_t s_prov_handler;
static desk_companion_network_callback_t s_callback;
static void *s_callback_context;
/* Security 1 的 PoP 指针必须保持有效直到配网结束。 */
static char s_pop[17];
static char s_service_name[20];
static char s_qr_payload[160];

static esp_err_t network_start_provisioning(void);

static esp_err_t network_clear_credentials_backup(void)
{
    nvs_handle_t store;
    esp_err_t error = nvs_open("desk_network", NVS_READWRITE, &store);
    if (error != ESP_OK)
    {
        return error;
    }
    error = nvs_erase_key(store, "sta_backup");
    if (error == ESP_ERR_NVS_NOT_FOUND)
    {
        error = ESP_OK;
    }
    if (error == ESP_OK)
    {
        error = nvs_commit(store);
    }
    nvs_close(store);
    return error;
}

static esp_err_t network_restore_credentials_backup(void)
{
    nvs_handle_t store;
    esp_err_t error = nvs_open("desk_network", NVS_READONLY, &store);
    if (error == ESP_ERR_NVS_NOT_FOUND)
    {
        s_credentials_backup_pending = false;
        return ESP_OK;
    }
    if (error != ESP_OK)
    {
        return error;
    }
    wifi_config_t config = {0};
    size_t length = sizeof(config);
    error = nvs_get_blob(store, "sta_backup", &config, &length);
    nvs_close(store);
    if (error == ESP_ERR_NVS_NOT_FOUND)
    {
        s_credentials_backup_pending = false;
        return ESP_OK;
    }
    if (error != ESP_OK || length != sizeof(config))
    {
        return error != ESP_OK ? error : ESP_ERR_INVALID_SIZE;
    }
    error = esp_wifi_set_storage(WIFI_STORAGE_FLASH);
    if (error == ESP_OK)
    {
        error = esp_wifi_set_config(WIFI_IF_STA, &config);
    }
    if (error == ESP_OK)
    {
        error = network_clear_credentials_backup();
    }
    if (error == ESP_OK)
    {
        s_credentials_backup_pending = false;
        ESP_LOGI(TAG, "Restored Wi-Fi credentials from unfinished provisioning");
    }
    return error;
}

static esp_err_t network_backup_credentials(bool replace)
{
    if (s_credentials_backup_pending && !replace)
    {
        return ESP_OK;
    }
    wifi_config_t config = {0};
    esp_err_t error = esp_wifi_get_config(WIFI_IF_STA, &config);
    if (error != ESP_OK)
    {
        return error;
    }
    nvs_handle_t store;
    error = nvs_open("desk_network", NVS_READWRITE, &store);
    if (error != ESP_OK)
    {
        return error;
    }
    /* manager 收到凭据就会写 Flash；备份跨重启保留到新网络获取 IP。 */
    error = nvs_set_blob(store, "sta_backup", &config, sizeof(config));
    if (error == ESP_OK)
    {
        error = nvs_commit(store);
    }
    nvs_close(store);
    if (error == ESP_OK)
    {
        s_credentials_backup_pending = true;
    }
    return error;
}

static esp_err_t network_prepare_provisioning_manager(void)
{
    if (s_manager_initialized)
    {
        return ESP_OK;
    }
    wifi_prov_mgr_config_t manager_config = {
        .scheme = wifi_prov_scheme_ble,
        /* deinit 关闭 BLE；不永久释放控制器内存，以支持同次启动内 stop/start。 */
        .scheme_event_handler = WIFI_PROV_EVENT_HANDLER_NONE,
        .wifi_prov_conn_cfg = {.wifi_conn_attempts = 3},
    };
    esp_err_t error = wifi_prov_mgr_init(manager_config);
    if (error == ESP_OK)
    {
        s_manager_initialized = true;
    }
    return error;
}

static void network_log_memory(const char *stage)
{
    const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const uint32_t dma = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
    ESP_LOGI(TAG, "%s: internal free=%u largest=%u; DMA free=%u largest=%u",
             stage, (unsigned)heap_caps_get_free_size(internal),
             (unsigned)heap_caps_get_largest_free_block(internal),
             (unsigned)heap_caps_get_free_size(dma),
             (unsigned)heap_caps_get_largest_free_block(dma));
}

static esp_err_t network_prepare_wifi(void)
{
    if (s_wifi_initialized)
    {
        return ESP_OK;
    }
    s_sta_netif = esp_netif_create_default_wifi_sta();
    if (s_sta_netif == NULL)
    {
        return ESP_ERR_NO_MEM;
    }
    /* 静态 RX/TX 缓冲必须占用内部 RAM，先于显示和语音分配，stop/start 时也复用此路径。 */
    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    network_log_memory("before_wifi_init");
    esp_err_t error = esp_wifi_init(&init_config);
    if (error == ESP_OK)
    {
        s_wifi_initialized = true;
        network_log_memory("wifi_initialized");
    }
    else
    {
        network_log_memory("wifi_init_failed");
        esp_netif_destroy_default_wifi(s_sta_netif);
        s_sta_netif = NULL;
    }
    return error;
}

static void network_notify(bool ready, const char *qr_payload)
{
    if (s_callback != NULL)
    {
        s_callback(ready, qr_payload, s_callback_context);
    }
}

bool desk_companion_network_is_ready(void)
{
    return atomic_load(&s_running) && atomic_load(&s_ip_ready) && !atomic_load(&s_provisioning);
}

static void network_record_connection_failure(void)
{
    if (!atomic_load(&s_provisioning) && !atomic_load(&s_connected_once))
    {
        unsigned int failures = atomic_fetch_add(&s_connection_failures, 1) + 1;
        ESP_LOGW(TAG, "Startup Wi-Fi attempt failed: %u/%u", failures,
                 (unsigned int)CONFIG_DESK_COMPANION_WIFI_STARTUP_MAX_FAILURES);
    }
}

static void network_delete_fallback_task(void)
{
    /* 调用方持有连接锁，任务此时不在执行 BLE/NVS 操作。 */
    if (s_fallback_task != NULL)
    {
        vTaskDelete(s_fallback_task);
        s_fallback_task = NULL;
    }
}

static void network_connect(void)
{
    /* 配网任务可能正在初始化 BLE，定时器/事件任务不等待其连接锁。 */
    if (xSemaphoreTake(s_connect_mutex, 0) != pdTRUE)
    {
        return;
    }
    if (atomic_load(&s_connected_once))
    {
        network_delete_fallback_task();
    }
    /* 配网期间由官方 manager 管理尝试次数，避免两套重连互相干扰。 */
    if (atomic_load(&s_running) && !atomic_load(&s_provisioning) && !atomic_load(&s_ip_ready))
    {
        if (!atomic_load(&s_connected_once) &&
            atomic_load(&s_connection_failures) >= CONFIG_DESK_COMPANION_WIFI_STARTUP_MAX_FAILURES)
        {
            /* BLE 初始化转交独立任务，不能阻塞公共定时器或系统事件任务。 */
            if (s_fallback_task != NULL)
            {
                xTaskNotifyGive(s_fallback_task);
            }
            xSemaphoreGive(s_connect_mutex);
            return;
        }
        bool expected = false;
        if (atomic_compare_exchange_strong(&s_connecting, &expected, true))
        {
            esp_err_t error = esp_wifi_connect();
            if (error != ESP_OK)
            {
                if (atomic_exchange(&s_connecting, false))
                {
                    network_record_connection_failure();
                }
                ESP_LOGW(TAG, "Wi-Fi connect failed: %s", esp_err_to_name(error));
            }
        }
    }
    xSemaphoreGive(s_connect_mutex);
}

static void network_start_fallback(void)
{
    xSemaphoreTake(s_connect_mutex, portMAX_DELAY);
    if (atomic_load(&s_running) && !atomic_load(&s_provisioning) &&
        !atomic_load(&s_connected_once) && !atomic_load(&s_connecting) &&
        atomic_load(&s_connection_failures) >= CONFIG_DESK_COMPANION_WIFI_STARTUP_MAX_FAILURES)
    {
        /* 切换一开始就阻止迟到的 IP 事件启动语音，直到 BLE 完整退出。 */
        atomic_store(&s_provisioning, true);
        esp_err_t error = network_backup_credentials(false);
        if (error == ESP_OK)
        {
            error = network_prepare_provisioning_manager();
        }
        if (error == ESP_OK)
        {
            ESP_LOGW(TAG, "Startup Wi-Fi failure limit reached; starting BLE provisioning");
            network_log_memory("before_ble_fallback");
            error = network_start_provisioning();
        }
        if (error != ESP_OK)
        {
            ESP_LOGE(TAG, "BLE fallback failed: %s; will retry", esp_err_to_name(error));
            if (s_manager_initialized)
            {
                wifi_prov_mgr_deinit();
                s_manager_initialized = false;
            }
            atomic_store(&s_provisioning, false);
            if (atomic_load(&s_ip_ready))
            {
                network_notify(true, NULL);
            }
        }
    }
    xSemaphoreGive(s_connect_mutex);
}

static void network_fallback_task(void *argument)
{
    (void)argument;
    for (;;)
    {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        network_start_fallback();
    }
}

static void network_release_fallback_task(void)
{
    xSemaphoreTake(s_connect_mutex, portMAX_DELAY);
    network_delete_fallback_task();
    xSemaphoreGive(s_connect_mutex);
}

static void network_retry_callback(TimerHandle_t timer)
{
    (void)timer;
    network_connect();
}

static void network_event_handler(void *argument, esp_event_base_t base,
                                  int32_t event_id, void *event_data)
{
    (void)argument;
    if (!atomic_load(&s_running))
    {
        return;
    }
    if (base == WIFI_PROV_EVENT)
    {
        if (event_id == WIFI_PROV_CRED_RECV)
        {
            ESP_LOGI(TAG, "App supplied Wi-Fi credentials (password omitted)");
        }
        else if (event_id == WIFI_PROV_CRED_FAIL)
        {
            const wifi_prov_sta_fail_reason_t *reason = event_data;
            ESP_LOGW(TAG, "Provisioning failed: %s; correct credentials in App",
                     *reason == WIFI_PROV_STA_AUTH_ERROR ? "authentication" : "AP unavailable");
            esp_err_t error = wifi_prov_mgr_reset_sm_state_on_failure();
            if (error != ESP_OK)
            {
                ESP_LOGW(TAG, "Provisioning retry reset failed: %s", esp_err_to_name(error));
            }
        }
        else if (event_id == WIFI_PROV_CRED_SUCCESS)
        {
            if (s_credentials_backup_pending)
            {
                /* 先将备份更新为已验证的新配置，删除失败时下次启动也不会回退旧密码。 */
                esp_err_t error = network_backup_credentials(true);
                if (error == ESP_OK)
                {
                    error = network_clear_credentials_backup();
                }
                if (error != ESP_OK)
                {
                    ESP_LOGW(TAG, "Clear old Wi-Fi backup failed: %s", esp_err_to_name(error));
                }
                else
                {
                    s_credentials_backup_pending = false;
                }
            }
            ESP_LOGI(TAG, "Provisioning successful; Wi-Fi credentials saved in NVS");
        }
        else if (event_id == WIFI_PROV_END)
        {
            /* 官方事件回调允许在 END 后释放 manager，普通 STA 重连随后接管。 */
            wifi_prov_mgr_deinit();
            s_manager_initialized = false;
            atomic_store(&s_provisioning, false);
            ESP_LOGI(TAG, "Provisioning service stopped");
            network_log_memory("ble_provisioning_stopped");
            /* BLE 已关闭后才允许 App 启动语音，避免控制器与音频任务争用内部 RAM。 */
            if (atomic_load(&s_ip_ready))
            {
                network_notify(true, NULL);
            }
        }
    }
    else if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START)
    {
        network_connect();
    }
    else if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED)
    {
        const wifi_event_sta_disconnected_t *event = event_data;
        atomic_store(&s_ip_ready, false);
        /* 只统计正在连接的失败，忽略主动断开和配网扫描产生的断开事件。 */
        if (atomic_exchange(&s_connecting, false))
        {
            network_record_connection_failure();
        }
        network_notify(false, NULL);
        ESP_LOGW(TAG, "Wi-Fi disconnected: reason=%u", (unsigned int)event->reason);
    }
    else if (base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP)
    {
        const ip_event_got_ip_t *event = event_data;
        bool changed = !atomic_load(&s_ip_ready) || s_ip_address != event->ip_info.ip.addr;
        s_ip_address = event->ip_info.ip.addr;
        atomic_store(&s_ip_ready, true);
        atomic_store(&s_connected_once, true);
        atomic_store(&s_connection_failures, 0);
        atomic_store(&s_connecting, false);
        /* 事件任务不能等待 BLE 初始化持有的锁；忙时由下次定时检查回收内部栈。 */
        if (xSemaphoreTake(s_connect_mutex, 0) == pdTRUE)
        {
            network_delete_fallback_task();
            xSemaphoreGive(s_connect_mutex);
        }
        ESP_LOGI(TAG, "IP_EVENT_STA_GOT_IP: " IPSTR, IP2STR(&event->ip_info.ip));
        if (changed && !atomic_load(&s_provisioning))
        {
            network_notify(true, NULL);
        }
    }
    else if (base == IP_EVENT && event_id == IP_EVENT_STA_LOST_IP)
    {
        atomic_store(&s_ip_ready, false);
        network_notify(false, NULL);
        /* 已关联但 DHCP 地址失效时重新关联，促使重新获取 IP。 */
        esp_err_t error = esp_wifi_disconnect();
        if (error != ESP_OK)
        {
            atomic_store(&s_connecting, false);
            ESP_LOGW(TAG, "Disconnect after IP loss failed: %s", esp_err_to_name(error));
        }
    }
}

desk_companion_status_t desk_companion_network_init(void)
{
    if (s_initialized)
    {
        return core_status_from_esp(network_prepare_wifi());
    }
    esp_err_t error = nvs_flash_init();
    if (error == ESP_ERR_NVS_NO_FREE_PAGES || error == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_LOGW(TAG, "NVS requires recovery; stored device settings will be reset");
        error = nvs_flash_erase();
        if (error == ESP_OK)
        {
            error = nvs_flash_init();
        }
    }
    if (error == ESP_OK)
    {
        ESP_LOGI(TAG, "NVS initialized");
        error = esp_netif_init();
    }
    if (error == ESP_OK)
    {
        error = esp_event_loop_create_default();
        if (error == ESP_ERR_INVALID_STATE)
        {
            error = ESP_OK;
        }
    }
    if (error != ESP_OK)
    {
        ESP_LOGE(TAG, "Network platform init failed: %s", esp_err_to_name(error));
        return core_status_from_esp(error);
    }
    if (s_connect_mutex == NULL)
    {
        s_connect_mutex = xSemaphoreCreateMutex();
    }
    if (s_connect_mutex == NULL)
    {
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    s_initialized = true;
    ESP_LOGI(TAG, "esp_netif and default event loop initialized");
    error = network_prepare_wifi();
    if (error != ESP_OK)
    {
        ESP_LOGE(TAG, "Wi-Fi preparation failed: %s", esp_err_to_name(error));
    }
    return core_status_from_esp(error);
}

desk_companion_status_t desk_companion_network_stop(void)
{
    atomic_store(&s_running, false);
    if (s_retry_timer != NULL)
    {
        if (xTimerDelete(s_retry_timer, portMAX_DELAY) != pdPASS)
        {
            return DESK_COMPANION_STATUS_FAILURE;
        }
        s_retry_timer = NULL;
    }
    if (s_connect_mutex != NULL)
    {
        network_release_fallback_task();
    }
    if (s_prov_handler != NULL)
    {
        esp_event_handler_instance_unregister(WIFI_PROV_EVENT, ESP_EVENT_ANY_ID, s_prov_handler);
        s_prov_handler = NULL;
    }
    if (s_manager_initialized)
    {
        wifi_prov_mgr_deinit();
        s_manager_initialized = false;
    }
    if (s_wifi_handler != NULL)
    {
        esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, s_wifi_handler);
        s_wifi_handler = NULL;
    }
    if (s_ip_handler != NULL)
    {
        esp_event_handler_instance_unregister(IP_EVENT, ESP_EVENT_ANY_ID, s_ip_handler);
        s_ip_handler = NULL;
    }
    esp_err_t error = ESP_OK;
    if (s_wifi_initialized)
    {
        xSemaphoreTake(s_connect_mutex, portMAX_DELAY);
        esp_wifi_stop();
        if (s_credentials_backup_pending)
        {
            error = network_restore_credentials_backup();
        }
        esp_err_t deinit_error = esp_wifi_deinit();
        if (error == ESP_OK)
        {
            error = deinit_error;
        }
        s_wifi_initialized = false;
        xSemaphoreGive(s_connect_mutex);
    }
    if (s_sta_netif != NULL)
    {
        esp_netif_destroy_default_wifi(s_sta_netif);
        s_sta_netif = NULL;
    }
    atomic_store(&s_ip_ready, false);
    atomic_store(&s_connecting, false);
    atomic_store(&s_provisioning, false);
    atomic_store(&s_connected_once, false);
    atomic_store(&s_connection_failures, 0);
    s_callback = NULL;
    s_callback_context = NULL;
    return core_status_from_esp(error);
}

static esp_err_t network_start_provisioning(void)
{
    uint8_t mac[6];
    esp_err_t error = esp_wifi_get_mac(WIFI_IF_STA, mac);
    if (error != ESP_OK)
    {
        return error;
    }
    snprintf(s_service_name, sizeof(s_service_name), "PROV_%02X%02X%02X", mac[3], mac[4], mac[5]);
    uint32_t random_words[2];
    esp_fill_random(random_words, sizeof(random_words));
    snprintf(s_pop, sizeof(s_pop), "%08lx%08lx",
             (unsigned long)random_words[0], (unsigned long)random_words[1]);
    snprintf(s_qr_payload, sizeof(s_qr_payload),
             "{\"ver\":\"v1\",\"name\":\"%s\",\"pop\":\"%s\",\"transport\":\"ble\",\"security\":1}",
             s_service_name, s_pop);
    atomic_store(&s_provisioning, true);
    /* BLE 不使用 service_key；配网会话通过 Security 1 + 每次随机 PoP 加密。 */
    error = wifi_prov_mgr_start_provisioning(WIFI_PROV_SECURITY_1, s_pop, s_service_name, NULL);
    if (error != ESP_OK)
    {
        /* 调用方完成 manager/凭据清理后再恢复重连，避免失败回滚期间收到迟到 IP。 */
        return error;
    }
    ESP_LOGI(TAG, "Scan screen QR with ESP BLE Provisioning App; BLE device=%s", s_service_name);
    /* 串口备用二维码链接只含本次配网 PoP，不包含路由器密码。 */
    ESP_LOGI(TAG, "QR fallback: https://espressif.github.io/esp-jumpstart/qrcode.html?data=%%7B%%22ver%%22%%3A%%22v1%%22%%2C%%22name%%22%%3A%%22%s%%22%%2C%%22pop%%22%%3A%%22%s%%22%%2C%%22transport%%22%%3A%%22ble%%22%%2C%%22security%%22%%3A1%%7D",
             s_service_name, s_pop);
    network_notify(false, s_qr_payload);
    return ESP_OK;
}

desk_companion_status_t desk_companion_network_reprovision(void)
{
    if (!s_initialized || s_connect_mutex == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    xSemaphoreTake(s_connect_mutex, portMAX_DELAY);
    if (!atomic_load(&s_running) || atomic_load(&s_provisioning))
    {
        xSemaphoreGive(s_connect_mutex);
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    /* 先屏蔽自动重连及迟到 IP 通知，再初始化 BLE；Wi-Fi 缓冲继续复用。 */
    atomic_store(&s_provisioning, true);
    atomic_store(&s_connecting, false);
    /* 首次联网前的兜底任务继续保留；手动配网失败后仍能处理开机重试上限。 */
    bool service_attempted = false;
    esp_err_t error = network_backup_credentials(false);
    if (error == ESP_OK)
    {
        error = network_prepare_provisioning_manager();
    }
    if (error == ESP_OK)
    {
        network_notify(false, NULL);
        atomic_store(&s_ip_ready, false);
        network_log_memory("before_manual_provisioning");
        service_attempted = true;
        error = network_start_provisioning();
    }
    if (error != ESP_OK)
    {
        ESP_LOGE(TAG, "Manual BLE provisioning failed: %s", esp_err_to_name(error));
        if (s_manager_initialized)
        {
            wifi_prov_mgr_deinit();
            s_manager_initialized = false;
        }
        /* 不清除整个 NVS；启动失败恢复旧路由器，配网中断则由下次开机恢复。 */
        if (service_attempted && s_credentials_backup_pending)
        {
            esp_err_t restore_error = network_restore_credentials_backup();
            if (restore_error != ESP_OK)
            {
                ESP_LOGE(TAG, "Restore Wi-Fi after provisioning failure: %s", esp_err_to_name(restore_error));
            }
        }
        atomic_store(&s_provisioning, false);
        if (atomic_load(&s_ip_ready))
        {
            network_notify(true, NULL);
        }
    }
    xSemaphoreGive(s_connect_mutex);
    return core_status_from_esp(error);
}

desk_companion_status_t desk_companion_network_start(
    desk_companion_network_callback_t callback, void *context)
{
    if (!s_initialized || atomic_load(&s_running))
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    s_callback = callback;
    s_callback_context = context;
    esp_err_t error = network_prepare_wifi();
    if (error != ESP_OK)
    {
        goto failed;
    }
    /* 上次配网中断或断电时，优先恢复旧配置，再判断是否需要首次配网。 */
    error = network_restore_credentials_backup();
    if (error != ESP_OK)
    {
        goto failed;
    }
    error = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
        network_event_handler, NULL, &s_wifi_handler);
    if (error == ESP_OK)
    {
        error = esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID,
            network_event_handler, NULL, &s_ip_handler);
    }
    if (error == ESP_OK)
    {
        error = esp_event_handler_instance_register(WIFI_PROV_EVENT, ESP_EVENT_ANY_ID,
            network_event_handler, NULL, &s_prov_handler);
    }
    if (error != ESP_OK)
    {
        goto failed;
    }
    error = network_prepare_provisioning_manager();
    if (error != ESP_OK)
    {
        goto failed;
    }
    bool provisioned = false;
#ifdef CONFIG_DESK_COMPANION_FORCE_PROVISIONING
    /* 仅清空 Wi-Fi 凭据，保留 UUID 和云端绑定信息。 */
    error = wifi_prov_mgr_reset_provisioning();
#else
    error = wifi_prov_mgr_is_provisioned(&provisioned);
#endif
    if (error != ESP_OK)
    {
        goto failed;
    }
    s_retry_timer = xTimerCreate("wifi_retry",
        pdMS_TO_TICKS(CONFIG_DESK_COMPANION_WIFI_RETRY_INTERVAL_MS),
        pdTRUE, NULL, network_retry_callback);
    if (s_retry_timer == NULL)
    {
        error = ESP_ERR_NO_MEM;
        goto failed;
    }
    atomic_store(&s_running, true);
    if (!provisioned)
    {
        network_log_memory("before_ble_provisioning");
        error = network_start_provisioning();
    }
    else
    {
        wifi_prov_mgr_deinit();
        s_manager_initialized = false;
        if (xTaskCreate(network_fallback_task, "wifi_fallback", NETWORK_FALLBACK_STACK_SIZE,
                        NULL, 4, &s_fallback_task) != pdPASS)
        {
            error = ESP_ERR_NO_MEM;
            goto failed;
        }
        error = esp_wifi_set_mode(WIFI_MODE_STA);
        if (error == ESP_OK)
        {
            error = esp_wifi_start();
        }
        ESP_LOGI(TAG, "Using saved Wi-Fi credentials; waiting for router IP");
    }
    if (error != ESP_OK)
    {
        goto failed;
    }
    /* 相机和双向语音需要持续低延迟；默认 modem sleep 会等待 DTIM 才接收数据。 */
    esp_err_t power_error = esp_wifi_set_ps(WIFI_PS_NONE);
    if (power_error != ESP_OK)
    {
        ESP_LOGW(TAG, "Wi-Fi low-latency mode unavailable: %s", esp_err_to_name(power_error));
    }
    if (xTimerStart(s_retry_timer, portMAX_DELAY) != pdPASS)
    {
        error = ESP_FAIL;
        goto failed;
    }
    return DESK_COMPANION_STATUS_OK;

failed:
    ESP_LOGE(TAG, "Wi-Fi/provisioning startup failed: %s", esp_err_to_name(error));
    network_log_memory("network_start_failed");
    desk_companion_network_stop();
    return core_status_from_esp(error);
}
