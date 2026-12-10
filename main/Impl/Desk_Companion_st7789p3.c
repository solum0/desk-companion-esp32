/*
 * ST7789P3 LCD 驱动绑定：SPI2 + esp_lcd 面板框架。
 * 面板总线和 DMA 由 esp_lcd 管理，
 * 本文件只做板级参数绑定，并通过 private 头向 Impl 显示适配 暴露原厂句柄。
 */
#include "Desk_Companion_st7789p3.h"

#include "Desk_Companion_board_pins.h"
#include "Desk_Companion_pca9557_board.h"
#include "Desk_Companion_core_gpio.h"
#include "Desk_Companion_display_esp32.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TAG "st7789p3"
#define DISPLAY_SPI_CLOCK_HZ 40000000
/* 单次 DMA 上限为 40 行；覆盖 LVGL 的每个绘制块，不拆分颜色事务。 */
#define DISPLAY_TRANSFER_BYTES (BOARD_LCD_WIDTH * 40 * 2)

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_panel_io;

/**
 * @brief 初始化 SPI2 与 ST7789P3 面板，配置为 240x320/RGB565；背光保持关闭。
 *
 * 背光不在此点亮，需等首帧绘制完成后再调用 st7789p3_backlight_on()。
 */
desk_companion_status_t st7789p3_init(void)
{
    if (s_panel != NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }

    if (core_gpio_output_init(BOARD_LCD_BACKLIGHT_GPIO, false) != DESK_COMPANION_STATUS_OK)
    {
        return DESK_COMPANION_STATUS_IO;
    }

    /*
     * LCD RES 在 PCA9557 P2；先复位，再由 ST7789 驱动发送软件复位。
     * 硬复位低电平保持 10 ms、释放后等待 120 ms，满足面板上电时序要求。
     */
    if (pca9557_board_set(PCA9557_LCD_RESET, false) != DESK_COMPANION_STATUS_OK)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
    if (pca9557_board_set(PCA9557_LCD_RESET, true) != DESK_COMPANION_STATUS_OK)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    vTaskDelay(pdMS_TO_TICKS(120));

    /* SPI2 专供 LCD：只接 SCLK/MOSI，无 MISO/写保。 */
    spi_bus_config_t bus_config = {
        .sclk_io_num = BOARD_LCD_SCK_GPIO,
        .mosi_io_num = BOARD_LCD_MOSI_GPIO,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = DISPLAY_TRANSFER_BYTES,
    };
    esp_err_t err = spi_bus_initialize(SPI2_HOST, &bus_config, SPI_DMA_CH_AUTO);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "SPI bus init failed: %s", esp_err_to_name(err));
        return DESK_COMPANION_STATUS_IO;
    }

    esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = BOARD_LCD_CS_GPIO,
        .dc_gpio_num = BOARD_LCD_DC_GPIO,
        .spi_mode = 0,
        .pclk_hz = DISPLAY_SPI_CLOCK_HZ,
        .trans_queue_depth = 2,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    err = esp_lcd_new_panel_io_spi(SPI2_HOST, &io_config, &s_panel_io);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "LCD IO init failed: %s", esp_err_to_name(err));
        return DESK_COMPANION_STATUS_IO;
    }

    /*
     * 面板配置：reset 脚已由 PCA9557 手动控制，故填 -1 避免驱动重复拉复位。
     * RGB565 / 小端字节序需与 LVGL 侧的 LV_COLOR_FORMAT_RGB565 一致。
     */
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = -1,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .data_endian = LCD_RGB_DATA_ENDIAN_LITTLE,
        .bits_per_pixel = 16,
    };
    err = esp_lcd_new_panel_st7789(s_panel_io, &panel_config, &s_panel);
    /* 依次完成软件复位、初始化、开屏；任一步失败即整体视为初始化失败。 */
    if (err == ESP_OK)
    {
        err = esp_lcd_panel_reset(s_panel);
    }
    if (err == ESP_OK)
    {
        err = esp_lcd_panel_init(s_panel);
    }
    if (err == ESP_OK)
    {
        /* 本板 ST7789P3 需要 INVON；默认 INVOFF 会把黑底和相机颜色显示成负片。 */
        err = esp_lcd_panel_invert_color(s_panel, true);
    }
    if (err == ESP_OK)
    {
        err = esp_lcd_panel_disp_on_off(s_panel, true);
    }
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "ST7789P3 init failed: %s", esp_err_to_name(err));
        return DESK_COMPANION_STATUS_IO;
    }

    ESP_LOGI(TAG, "ST7789P3 ready: %dx%d, SPI=%d MHz", BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT,
             DISPLAY_SPI_CLOCK_HZ / 1000000);
    return DESK_COMPANION_STATUS_OK;
}

/* 供 Impl 显示适配 的 LVGL 绑定使用；普通业务代码不得包含 Desk_Companion_display_esp32.h。 */
esp_lcd_panel_handle_t st7789p3_panel_handle(void)
{
    return s_panel;
}

/* 面板 IO 句柄（含 CS/DC/SPI 时序），LVGL port 需要它来提交绘制事务。 */
esp_lcd_panel_io_handle_t st7789p3_io_handle(void)
{
    return s_panel_io;
}

/**
 * @brief 点亮背光（GPIO45 高有效）。应在界面首帧绘制完成后调用，避免白屏闪烁。
 */
desk_companion_status_t st7789p3_backlight_on(void)
{
    return core_gpio_set(BOARD_LCD_BACKLIGHT_GPIO, true);
}
