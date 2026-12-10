/*
 * 板级 I2C0 初始化入口：为 PCA9557、CST816D、AHT20、QMI8658A 与摄像头 SCCB 共用一条总线。
 */
#include "Desk_Companion_board_i2c.h"

#include "Desk_Companion_board_pins.h"
#include "Desk_Companion_core_i2c.h"
#include "esp_log.h"

#if CONFIG_I2CDEV_USE_LEGACY_DRIVER || CONFIG_SCCB_HARDWARE_I2C_DRIVER_LEGACY
#error "Desk Companion I2C0 requires i2cdev and camera SCCB to use the new master driver"
#endif

#define TAG "board_i2c"

/**
 * @brief 初始化 I2C0 总线（SDA=GPIO1、SCL=GPIO2）。
 *
 * 必须在任何 I2C 器件初始化之前调用，是整个启动流程的第一步。
 */
desk_companion_status_t board_i2c_init(void)
{
    // i2cdev 组件统一管理 I2C0；首次访问 PCA9557 时建立总线。
    desk_companion_status_t status = core_i2c_init();
    if (status != DESK_COMPANION_STATUS_OK)
    {
        ESP_LOGE(TAG, "I2C0 init failed: status=%d", (int)status);
        return status;
    }

    ESP_LOGI(TAG, "I2C0 manager ready (i2c_master) on SDA=GPIO%d SCL=GPIO%d", BOARD_I2C_SDA_GPIO,
             BOARD_I2C_SCL_GPIO);
    return DESK_COMPANION_STATUS_OK;
}
