/*
 * GPIO 适配实现（ESP32）：封装最小的输出/上拉/读电平能力。
 * 触摸按键等需要中断或复杂 ISR 的场景仍由 Impl 直接使用原厂组件。
 */
#include "Desk_Companion_core_gpio.h"

#include "Desk_Companion_core_status.h"
#include "driver/gpio.h"

/**
 * @brief 配置为输出并立即写入初始电平。
 * @param high 初始输出电平（true=高）。
 */
desk_companion_status_t core_gpio_output_init(int pin, bool high)
{
    if (!GPIO_IS_VALID_OUTPUT_GPIO(pin))
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    gpio_config_t config = {
        .pin_bit_mask = 1ULL << pin,
        .mode = GPIO_MODE_OUTPUT,
    };
    esp_err_t status = gpio_config(&config);
    return status == ESP_OK ? core_gpio_set(pin, high) : core_status_from_esp(status);
}

/** @brief 设置输出电平（引脚须已配置为输出）。 */
desk_companion_status_t core_gpio_set(int pin, bool high)
{
    if (!GPIO_IS_VALID_OUTPUT_GPIO(pin))
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    return core_status_from_esp(gpio_set_level(pin, high));
}

/** @brief 启用内部上拉（用于 FPC2 触摸 INT 这类无外部上拉的信号）。 */
desk_companion_status_t core_gpio_pull_up(int pin)
{
    if (!GPIO_IS_VALID_GPIO(pin))
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    return core_status_from_esp(gpio_set_pull_mode(pin, GPIO_PULLUP_ONLY));
}

/** @brief 读取引脚电平（0/1）；引脚非法时返回 -1。 */
int core_gpio_get(int pin)
{
    return GPIO_IS_VALID_GPIO(pin) ? gpio_get_level(pin) : -1;
}
