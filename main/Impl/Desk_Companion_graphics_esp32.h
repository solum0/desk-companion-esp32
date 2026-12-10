#ifndef DESK_COMPANION_GRAPHICS_ESP32_H
#define DESK_COMPANION_GRAPHICS_ESP32_H

#include "Desk_Companion_graphics_port.h"
#include "Desk_Companion_status.h"
#include <stddef.h>

/* Impl 的 LVGL 平台绑定；调用方不持有原厂句柄。 */

/**
 * @brief 初始化 LVGL 端口、显示与触摸设备。
 * @param port 输出图形端口；触摸初始化失败时保留已可用的显示能力。
 */
desk_companion_status_t graphics_esp32_init(graphics_port_t *port);

/* 只验证提交和 DMA 完成，不能证明物理面板的每个像素可见。 */
desk_companion_status_t graphics_esp32_check_refresh(void);

/* 仅诊断构建使用；调用方持图形锁，截取实际提交给 LCD 的 RGB565 数据。 */
bool graphics_esp32_capture_start(void);
uint16_t *graphics_esp32_capture_finish(size_t *pixels);

#endif
