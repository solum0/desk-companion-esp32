#ifndef DESK_COMPANION_ST7789P3_H
#define DESK_COMPANION_ST7789P3_H

#include "Desk_Companion_status.h"

/** @brief 初始化 FPC1 的 240x320 ST7789P3，背光保持关闭。 */
desk_companion_status_t st7789p3_init(void);
/** @brief 完成第一帧绘制后点亮背光。 */
desk_companion_status_t st7789p3_backlight_on(void);

#endif // DESK_COMPANION_ST7789P3_H
