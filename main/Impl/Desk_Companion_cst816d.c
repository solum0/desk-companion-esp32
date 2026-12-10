/*
 * CST816D 电容触摸：FPC2 上的 I2C 器件，复用 Espressif esp_lcd_touch_cst816s 组件。
 * 与架构文档例外条款一致：触摸 I2C IO 由原厂组件创建（新主机驱动），
 * 本文件只绑定板级参数，句柄仅通过 private 头交给 Impl 显示适配。
 */
#include "Desk_Companion_cst816d.h"

#include "Desk_Companion_board_pins.h"
#include "Desk_Companion_pca9557_board.h"
#include "Desk_Companion_core_gpio.h"
#include "Desk_Companion_display_esp32.h"
#include "driver/i2c_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_touch_cst816s.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TAG "cst816d"

static esp_lcd_touch_handle_t s_touch;

/**
 * @brief 复位并初始化 FPC2 上的 CST816D，返回可供 LVGL 绑定的触摸句柄。
 *
 * 依赖 board_i2c_init() 与 pca9557_board_init() 已完成。
 */
desk_companion_status_t cst816d_init(void)
{
    if (s_touch != NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    /* 触摸 RESET 在 PCA9557 P3：低有效复位，释放后等待 20 ms 内部电源稳定。 */
    if (pca9557_board_set(PCA9557_TOUCH_RESET, false) != DESK_COMPANION_STATUS_OK)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    vTaskDelay(pdMS_TO_TICKS(5));
    if (pca9557_board_set(PCA9557_TOUCH_RESET, true) != DESK_COMPANION_STATUS_OK)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    vTaskDelay(pdMS_TO_TICKS(20));

    esp_lcd_panel_io_i2c_config_t io_config = ESP_LCD_TOUCH_IO_I2C_CST816S_CONFIG();
    /* PCA9557 首次访问已建立 I2C0；复用句柄，禁止重复创建总线。 */
    io_config.scl_speed_hz = 100000;
    i2c_master_bus_handle_t bus = NULL;
    esp_err_t err = i2c_master_get_bus_handle(BOARD_I2C_PORT_NUM, &bus);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "Shared I2C0 unavailable: %s", esp_err_to_name(err));
        return DESK_COMPANION_STATUS_IO;
    }
    esp_lcd_panel_io_handle_t io = NULL;
    err = esp_lcd_new_panel_io_i2c(bus, &io_config, &io);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "Touch I2C IO failed: %s", esp_err_to_name(err));
        return DESK_COMPANION_STATUS_IO;
    }

    esp_lcd_touch_config_t config = {
        .x_max = BOARD_LCD_WIDTH,
        .y_max = BOARD_LCD_HEIGHT,
        /* 复位已由 PCA9557 手动控制，故驱动侧填 -1。 */
        .rst_gpio_num = -1,
        .int_gpio_num = BOARD_TOUCH_INT_GPIO,
        .levels = {.reset = 0, .interrupt = 0},
        /* 朝向按板上实测配置，见 board_pins.h：触摸 X 轴与 LCD 显示方向相反。 */
        .flags = {.swap_xy = BOARD_TOUCH_SWAP_XY,
                  .mirror_x = BOARD_TOUCH_MIRROR_X,
                  .mirror_y = BOARD_TOUCH_MIRROR_Y},
    };
    err = esp_lcd_touch_new_i2c_cst816s(io, &config, &s_touch);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "CST816D init failed: %s", esp_err_to_name(err));
        esp_lcd_panel_io_del(io);
        return DESK_COMPANION_STATUS_IO;
    }
    /*
     * FPC2 的 INT 没有外部上拉；组件默认仅配置输入和下降沿中断。
     * 打开内部上拉可避免 INT 悬空导致 LVGL 反复读取到"触摸中"状态。
     */
    desk_companion_status_t pull_status = core_gpio_pull_up(BOARD_TOUCH_INT_GPIO);
    if (pull_status != DESK_COMPANION_STATUS_OK)
    {
        ESP_LOGE(TAG, "Touch IRQ pull-up failed: status=%d", (int)pull_status);
        return DESK_COMPANION_STATUS_IO;
    }
    ESP_LOGI(TAG, "CST816D ready on FPC2, IRQ GPIO%d level=%d (pull-up)",
             BOARD_TOUCH_INT_GPIO, core_gpio_get(BOARD_TOUCH_INT_GPIO));
    return DESK_COMPANION_STATUS_OK;
}

esp_lcd_touch_handle_t cst816d_handle(void)
{
    return s_touch;
}
