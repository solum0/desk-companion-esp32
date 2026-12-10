#include "platform/led.h"
#include "sdkconfig.h"

#if CONFIG_BLINK_LED_GPIO

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "led_gpio";

esp_err_t platform_led_init(void)
{
    ESP_LOGI(TAG, "Using GPIO LED on GPIO %d", CONFIG_BLINK_GPIO);

    ESP_RETURN_ON_ERROR(gpio_reset_pin(CONFIG_BLINK_GPIO), TAG, "Failed to reset GPIO");
    return gpio_set_direction(CONFIG_BLINK_GPIO, GPIO_MODE_OUTPUT);
}

esp_err_t platform_led_set(bool on)
{
    return gpio_set_level(CONFIG_BLINK_GPIO, on ? 1 : 0);
}

#endif
