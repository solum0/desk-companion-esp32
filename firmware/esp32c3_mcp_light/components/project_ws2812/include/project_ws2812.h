#pragma once

#include <stdint.h>
#include "project_status.h"

project_status_t project_ws2812_init(void);
/* 设置整条灯带，brightness 为 0..255，输入颜色不被原地修改。 */
project_status_t project_ws2812_set_rgb(uint8_t red, uint8_t green, uint8_t blue,
                                      uint8_t brightness);
