#pragma once

#include <stdbool.h>

#include "esp_err.h"

/**
 * 初始化当前板级 LED 实现。
 */
esp_err_t platform_led_init(void);

/**
 * 设置 LED 的逻辑状态。
 *
 * @param on true 点亮 LED，false 熄灭 LED。
 */
esp_err_t platform_led_set(bool on);
