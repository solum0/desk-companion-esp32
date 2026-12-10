#include "platform/led.h"
#include "sdkconfig.h"

#if CONFIG_BLINK_LED_STRIP

#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "led_strip.h"

static const char *TAG = "led_strip";
static led_strip_handle_t s_led_strip;

esp_err_t platform_led_init(void)
{
    led_strip_config_t strip_config = {
        .strip_gpio_num = CONFIG_BLINK_GPIO,
        .max_leds = 1,
    };

#if CONFIG_BLINK_LED_STRIP_BACKEND_RMT
    led_strip_rmt_config_t backend_config = {
        .resolution_hz = 10 * 1000 * 1000,
        .flags.with_dma = false,
    };

    ESP_LOGI(TAG, "Using LED strip with RMT on GPIO %d", CONFIG_BLINK_GPIO);
    ESP_RETURN_ON_ERROR(led_strip_new_rmt_device(&strip_config,
                                                 &backend_config,
                                                 &s_led_strip),
                        TAG,
                        "Failed to create RMT LED strip");
#elif CONFIG_BLINK_LED_STRIP_BACKEND_SPI
    led_strip_spi_config_t backend_config = {
        .spi_bus = SPI2_HOST,
        .flags.with_dma = true,
    };

    ESP_LOGI(TAG, "Using LED strip with SPI on GPIO %d", CONFIG_BLINK_GPIO);
    ESP_RETURN_ON_ERROR(led_strip_new_spi_device(&strip_config,
                                                 &backend_config,
                                                 &s_led_strip),
                        TAG,
                        "Failed to create SPI LED strip");
#else
#error "Unsupported LED strip backend"
#endif

    return led_strip_clear(s_led_strip);
}

esp_err_t platform_led_set(bool on)
{
    if (!on) {
        return led_strip_clear(s_led_strip);
    }

    ESP_RETURN_ON_ERROR(led_strip_set_pixel(s_led_strip, 0, 16, 16, 16),
                        TAG,
                        "Failed to set LED pixel");
    return led_strip_refresh(s_led_strip);
}

#endif
