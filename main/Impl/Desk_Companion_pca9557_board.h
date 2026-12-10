#ifndef DESK_COMPANION_PCA9557_BOARD_H
#define DESK_COMPANION_PCA9557_BOARD_H

#include <stdbool.h>
#include <stdint.h>

#include "Desk_Companion_status.h"

#define PCA9557_BOARD_I2C_ADDRESS 0x19

typedef enum
{
    PCA9557_PA_CTRL = 1,
    PCA9557_LCD_RESET = 2,
    PCA9557_TOUCH_RESET = 3,
    PCA9557_CAMERA_RESET = 4,
    PCA9557_CAMERA_PWDN = 5,
} pca9557_board_pin_t;

/** @brief 在 I2C0 就绪后初始化 U19，P4 释放时保持高阻以遵守摄像头 2.8V 电平。 */
desk_companion_status_t pca9557_board_init(void);

/** @brief 控制板载外设；P4 的 high 表示高阻释放，由 R16 上拉到 2.8V。 */
desk_companion_status_t pca9557_board_set(pca9557_board_pin_t pin, bool high);

#endif // DESK_COMPANION_PCA9557_BOARD_H
