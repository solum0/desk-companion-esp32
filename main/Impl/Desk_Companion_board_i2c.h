#ifndef DESK_COMPANION_BOARD_I2C_H
#define DESK_COMPANION_BOARD_I2C_H

#include "Desk_Companion_status.h"

/** @brief 初始化供 PCA9557、CST816D、AHT20、QMI8658A 和摄像头共用的 I2C0。 */
desk_companion_status_t board_i2c_init(void);

#endif // DESK_COMPANION_BOARD_I2C_H
