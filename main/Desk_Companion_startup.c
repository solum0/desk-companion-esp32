/* composition root：仅执行平台/板级初始化和实现绑定。 */
#include "Desk_Companion_startup.h"
#include "Desk_Companion_board_i2c.h"
#include "Desk_Companion_pca9557_board.h"
#include "Desk_Companion_qmi8658a.h"
#include "Desk_Companion_ws2812b.h"
#include "Desk_Companion_network.h"
#include "Desk_Companion_xiaozhi_identity.h"
#include "Desk_Companion_graphics_esp32.h"
#include "Desk_Companion_xiaozhi_app.h"
#include "desk_companion_ota_port.h"
#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "desk_bootstrap";

static desk_companion_status_t startup_abort(desk_companion_status_t status)
{
    ws2812b_deinit();
    /* Wi-Fi 已提前预分配，后续板级/App 初始化失败也要释放该资源。 */
    desk_companion_status_t cleanup = desk_companion_network_stop();
    if (cleanup != DESK_COMPANION_STATUS_OK)
    {
        ESP_LOGW(TAG, "Network cleanup failed: status=%d", (int)cleanup);
    }
    return status;
}

/** @brief 每次开机独立检查陀螺仪 ACK，不受 OTA 自检开关影响。 */
static void startup_status_light_start(void)
{
    desk_companion_status_t light_status = ws2812b_init();
    desk_companion_status_t sensor_status = qmi8658a_probe();
    if (sensor_status != DESK_COMPANION_STATUS_OK)
    {
        ESP_LOGW(TAG, "QMI8658A ACK check failed: status=%d; breathing disabled", (int)sensor_status);
    }
    else
    {
        ESP_LOGI(TAG, "QMI8658A ACK check passed");
    }
    if (light_status != DESK_COMPANION_STATUS_OK)
    {
        ESP_LOGW(TAG, "Status light init failed: status=%d", (int)light_status);
        return;
    }
    if (sensor_status == DESK_COMPANION_STATUS_OK)
    {
        light_status = ws2812b_start_breathing();
        if (light_status != DESK_COMPANION_STATUS_OK)
        {
            ESP_LOGW(TAG, "Status light breathing failed: status=%d", (int)light_status);
        }
    }
}

desk_companion_status_t desk_companion_startup_start(void)
{
    desk_companion_status_t status = desk_companion_network_init();
    if (status != DESK_COMPANION_STATUS_OK)
    {
        desk_ota_boot_complete(false, "Storage error");
        return startup_abort(status);
    }
    status = desk_ota_boot_init();
    if (status != DESK_COMPANION_STATUS_OK)
    {
        desk_ota_boot_complete(false, "OTA journal error");
        return startup_abort(status);
    }
    if (status == DESK_COMPANION_STATUS_OK)
    {
        status = desk_companion_xiaozhi_identity_init();
    }
    if (status == DESK_COMPANION_STATUS_OK)
    {
        status = board_i2c_init();
    }
    if (status == DESK_COMPANION_STATUS_OK)
    {
        status = pca9557_board_init();
    }
    if (status != DESK_COMPANION_STATUS_OK)
    {
        desk_ota_boot_complete(false, "I2C error");
        return startup_abort(status);
    }
    /* ACK 或灯效失败只记录日志，正常业务继续启动。 */
    startup_status_light_start();
    graphics_port_t graphics = {0};
    status = graphics_esp32_init(&graphics);
    if (status != DESK_COMPANION_STATUS_OK)
    {
        ESP_LOGW(TAG, "Display init failed: status=%d; serial QR fallback is available", (int)status);
    }
    /* 普通启动复用已有效的镜像；OTA 待验证镜像由 App 在联网、语音启动后检查。 */
    if (!desk_ota_boot_pending())
    {
        status = desk_ota_boot_complete(true, NULL);
        if (status != DESK_COMPANION_STATUS_OK)
        {
            return startup_abort(status);
        }
        ESP_LOGI(TAG, "Normal boot: OTA self-test skipped");
    }
    status = desk_companion_xiaozhi_app_start(&graphics, desk_companion_network_reprovision);
    if (status != DESK_COMPANION_STATUS_OK)
    {
        return startup_abort(status);
    }
    status = desk_companion_network_start(desk_companion_xiaozhi_app_network_changed, NULL);
    if (status != DESK_COMPANION_STATUS_OK)
    {
        desk_companion_status_t cleanup = desk_companion_xiaozhi_app_stop();
        if (cleanup != DESK_COMPANION_STATUS_OK)
        {
            ESP_LOGW(TAG, "App cleanup failed: status=%d", (int)cleanup);
        }
        ws2812b_deinit();
    }
    return status;
}
