#include "desk_companion_reminder_port.h"
#include <stdlib.h>
#include <time.h>
#include <stdatomic.h>
#include <string.h>
#include "esp_netif_sntp.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "desk_reminder_port";
static bool s_sntp_initialized;
static atomic_bool s_time_valid;

static void reminder_time_synced(struct timeval *time)
{
    atomic_store(&s_time_valid, time->tv_sec >= INT64_C(1735689600));
    ESP_LOGI(TAG, "SNTP time synchronized");
}

desk_companion_status_t desk_reminder_port_init(void)
{
    /* 独立分区，不擦除 Wi-Fi、设备身份或已有提醒。 */
    esp_err_t error = nvs_flash_init_partition("reminders");
    if (error != ESP_OK)
    {
        ESP_LOGE(TAG, "Reminder NVS init failed: %s", esp_err_to_name(error));
        return DESK_COMPANION_STATUS_IO;
    }
    atomic_store(&s_time_valid, time(NULL) >= INT64_C(1735689600));
    return DESK_COMPANION_STATUS_OK;
}

void desk_reminder_port_deinit(void)
{
    if (s_sntp_initialized)
    {
        esp_netif_sntp_deinit();
        s_sntp_initialized = false;
    }
    nvs_flash_deinit_partition("reminders");
}

desk_companion_status_t desk_reminder_port_sync_start(void)
{
    if (!s_sntp_initialized)
    {
        esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.aliyun.com");
        config.sync_cb = reminder_time_synced;
        esp_err_t error = esp_netif_sntp_init(&config);
        if (error != ESP_OK)
        {
            return DESK_COMPANION_STATUS_IO;
        }
        s_sntp_initialized = true;
    }
    else if (esp_netif_sntp_start() != ESP_OK)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    return DESK_COMPANION_STATUS_OK;
}

int64_t desk_reminder_port_now(void)
{
    return atomic_load(&s_time_valid) ? (int64_t)time(NULL) : 0;
}

/* CRC 覆盖完整业务快照；schema 版本由业务层校验。 */
static uint32_t reminder_crc(const uint8_t *data, size_t size)
{
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < size; ++i)
    {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit)
        {
            crc = (crc >> 1) ^ ((crc & 1) ? UINT32_C(0xedb88320) : 0);
        }
    }
    return ~crc;
}

desk_companion_status_t desk_reminder_port_load(void *data, size_t size)
{
    nvs_handle_t handle;
    esp_err_t error = nvs_open_from_partition("reminders", "schedule", NVS_READONLY, &handle);
    if (error == ESP_ERR_NVS_NOT_FOUND)
    {
        return DESK_COMPANION_STATUS_NOT_FOUND;
    }
    if (error != ESP_OK)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    size_t length = 0;
    error = nvs_get_blob(handle, "snapshot", NULL, &length);
    if (error == ESP_ERR_NVS_NOT_FOUND)
    {
        nvs_close(handle);
        return DESK_COMPANION_STATUS_NOT_FOUND;
    }
    uint32_t expected_crc = 0;
    uint8_t *snapshot = malloc(size + sizeof(expected_crc));
    if (snapshot == NULL)
    {
        nvs_close(handle);
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    if (error == ESP_OK && length == size + sizeof(expected_crc))
    {
        error = nvs_get_blob(handle, "snapshot", snapshot, &length);
        if (error == ESP_OK)
        {
            memcpy(&expected_crc, snapshot, sizeof(expected_crc));
            memcpy(data, snapshot + sizeof(expected_crc), size);
        }
    }
    else
    {
        error = ESP_FAIL;
    }
    nvs_close(handle);
    free(snapshot);
    if (error != ESP_OK || reminder_crc(data, size) != expected_crc)
    {
        ESP_LOGE(TAG, "Invalid reminder snapshot; storage preserved");
        return DESK_COMPANION_STATUS_IO;
    }
    return DESK_COMPANION_STATUS_OK;
}

desk_companion_status_t desk_reminder_port_save(const void *data, size_t size)
{
    nvs_handle_t handle;
    esp_err_t error = nvs_open_from_partition("reminders", "schedule", NVS_READWRITE, &handle);
    if (error != ESP_OK)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    uint32_t crc = reminder_crc(data, size);
    uint8_t *snapshot = malloc(size + sizeof(crc));
    if (snapshot == NULL)
    {
        nvs_close(handle);
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    memcpy(snapshot, &crc, sizeof(crc));
    memcpy(snapshot + sizeof(crc), data, size);
    /* CRC 和数据放在同一个 NVS blob，掉电不会产生新旧两键混合。 */
    error = nvs_set_blob(handle, "snapshot", snapshot, size + sizeof(crc));
    if (error == ESP_OK)
    {
        error = nvs_commit(handle);
    }
    nvs_close(handle);
    free(snapshot);
    if (error != ESP_OK)
    {
        ESP_LOGE(TAG, "Reminder save failed: %s", esp_err_to_name(error));
    }
    return error == ESP_OK ? DESK_COMPANION_STATUS_OK : DESK_COMPANION_STATUS_IO;
}
