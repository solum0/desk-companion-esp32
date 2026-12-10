#ifndef DESK_COMPANION_BOARD_PINS_H
#define DESK_COMPANION_BOARD_PINS_H

/**
 * @brief U15 ESP32-S3-WROOM-1-N16R8 板级连接。
 *
 * 依据 2026-09-29 原理图网表整理的 screen.txt；FPC1 是 LCD，FPC2 是触摸，
 * FPC3 是 OV3660。连接器位号和模组规格书脚号镜像，软件只使用实际 GPIO。
 *
 * 本文件是 Impl 私有引脚表，调用方通过器件接口访问硬件
 * （需要引脚时应通过具体器件接口，如 ns4168_init()）。
 */

/* ---- 按键与 I2C0（PCA9557 / CST816D / AHT20 / QMI8658A / 摄像头 SCCB 共用）---- */

/* GPIO0：板载按键，外部上拉、按下为低电平。 */
#define BOARD_KEY_GPIO 0

#define BOARD_I2C_SDA_GPIO 1
#define BOARD_I2C_SCL_GPIO 2
#define BOARD_I2C_PORT_NUM 0
#define BOARD_AHT20_I2C_ADDRESS 0x38
#define BOARD_QMI8658A_I2C_ADDRESS 0x6B // U18 SDO/SA0 接地，使用 7 位地址。
/* GPIO47：PCA9557 复位（低有效）。 */
#define BOARD_PCA_RESET_GPIO 47

/* ---- FPC1 LCD（ST7789P3，SPI2）---- */

#define BOARD_LCD_CS_GPIO 38
#define BOARD_LCD_SCK_GPIO 39
#define BOARD_LCD_MOSI_GPIO 40
#define BOARD_LCD_DC_GPIO 41
/* GPIO45：背光（高有效），首帧绘制完成后才点亮。 */
#define BOARD_LCD_BACKLIGHT_GPIO 45
#define BOARD_LCD_WIDTH 240
#define BOARD_LCD_HEIGHT 320

/* FPC2 触摸中断（GPIO48，无外部上拉，启用内部上拉）。 */
#define BOARD_TOUCH_INT_GPIO 48

/*
 * FPC2 触摸屏（CST816D）相对 LCD 的坐标朝向。
 * 已实测 X 轴反向，Y 轴正常，无需交换轴。
 * esp_lcd_touch 在驱动未实现硬件镜像回调时按 x = x_max - x 做软件镜像，此处即该开关。
 */
#define BOARD_TOUCH_SWAP_XY 0
#define BOARD_TOUCH_MIRROR_X 1
#define BOARD_TOUCH_MIRROR_Y 0

/* ---- FPC3 摄像头（OV3660）----
 * 注意：连接器 pin 号在板上刻意反序，D0~D7 的 GPIO 分配不按数值递增排列，
 * 排查图像异常时以本表为准，不要按 GPIO 编号大小推断接线顺序。 */
#define BOARD_CAM_XCLK_GPIO 8
#define BOARD_CAM_PCLK_GPIO 16
#define BOARD_CAM_VSYNC_GPIO 9
#define BOARD_CAM_HREF_GPIO 46
#define BOARD_CAM_D0_GPIO 7
#define BOARD_CAM_D1_GPIO 5
#define BOARD_CAM_D2_GPIO 4
#define BOARD_CAM_D3_GPIO 6
#define BOARD_CAM_D4_GPIO 15
#define BOARD_CAM_D5_GPIO 17
#define BOARD_CAM_D6_GPIO 18
#define BOARD_CAM_D7_GPIO 3

/* ---- 音频 ----
 * I2S1：NS4168 播放（BCLK/LRCLK/DOUT），24 kHz 单声道。
 * I2S0：LMD2718 PDM 麦克风（CLK/DIN），固定 16 kHz。
 * 两个端口必须分开：ESP32-S3 的 PDM 转换仅由 I2S0 提供。 */
#define BOARD_I2S_BCLK_GPIO 44
#define BOARD_I2S_WS_GPIO 43
#define BOARD_I2S_DOUT_GPIO 42
#define BOARD_I2S_PORT_NUM 1
#define BOARD_MIC_DATA_GPIO 10
#define BOARD_MIC_CLK_GPIO 11
#define BOARD_MIC_I2S_PORT_NUM 0

/* ---- 状态灯（WS2812B，RMT 驱动）---- */
#define BOARD_WS2812_DATA_GPIO 12
/* 板上 2 颗串联灯珠，驱动按此数量更新全部像素。 */
#define BOARD_WS2812_LED_COUNT 2

/* ---- SD 卡（SDMMC 1 位：CLK/CMD/DAT0；卡座 CD 未接 MCU）---- */
#define BOARD_SD_DAT0_GPIO 13
#define BOARD_SD_CLK_GPIO 14
#define BOARD_SD_CMD_GPIO 21

/* ---- USB（USB Serial/JTAG）---- */
#define BOARD_USB_D_MINUS_GPIO 19
#define BOARD_USB_D_PLUS_GPIO 20

#endif // DESK_COMPANION_BOARD_PINS_H
