#ifndef DESK_COMPANION_DISPLAY_ESP32_H
#define DESK_COMPANION_DISPLAY_ESP32_H

#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch.h"

/* 仅 Impl 内部的显示和触摸绑定使用，不属于公开器件接口。 */
esp_lcd_panel_handle_t st7789p3_panel_handle(void);
esp_lcd_panel_io_handle_t st7789p3_io_handle(void);
esp_lcd_touch_handle_t cst816d_handle(void);

#endif
