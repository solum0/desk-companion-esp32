/*
 * GPIO 项目接口（仅向 Impl 导出；不含任何 MCU 类型）。
 */
#ifndef DESK_COMPANION_CORE_GPIO_H
#define DESK_COMPANION_CORE_GPIO_H

#include <stdbool.h>
#include "Desk_Companion_status.h"

/** @brief 配置为推挽输出并设置初始电平。 */
desk_companion_status_t core_gpio_output_init(int pin, bool high);

/** @brief 设置输出电平。 */
desk_companion_status_t core_gpio_set(int pin, bool high);

/** @brief 打开内部上拉。 */
desk_companion_status_t core_gpio_pull_up(int pin);

/** @brief 读电平（0/1），引脚非法返回 -1。 */
int core_gpio_get(int pin);

#endif
