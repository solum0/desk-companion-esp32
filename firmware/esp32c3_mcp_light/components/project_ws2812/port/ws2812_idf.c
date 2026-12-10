#include "project_ws2812.h"
#include "sdkconfig.h"
#include "driver/spi_master.h"
#include "led_strip.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "ws2812";
static led_strip_handle_t s_strip;
static SemaphoreHandle_t s_lock;

project_status_t project_ws2812_init(void)
{
    /* BSP 私有适配例外：led_strip 框架需要直接绑定 RMT/SPI，Vendor 类型不向外泄漏。 */
    if (s_strip != NULL)
    {
        return PROJECT_ERR_INVALID_STATE;
    }
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL)
    {
        return PROJECT_ERR_NO_MEM;
    }
    const led_strip_config_t config = {
        .strip_gpio_num = CONFIG_PROJECT_WS2812_GPIO,
        .max_leds = CONFIG_PROJECT_WS2812_COUNT,
        .led_pixel_format = LED_PIXEL_FORMAT_GRB,
        .led_model = LED_MODEL_WS2812,
    };
#if CONFIG_PROJECT_WS2812_USE_RMT
    const led_strip_rmt_config_t backend = {
        .resolution_hz = 10000000,
        .flags.with_dma = false,
    };
    esp_err_t err = led_strip_new_rmt_device(&config, &backend, &s_strip);
#else
    const led_strip_spi_config_t backend = {
        .spi_bus = SPI2_HOST,
        .flags.with_dma = true,
    };
    esp_err_t err = led_strip_new_spi_device(&config, &backend, &s_strip);
#endif
    if (err == ESP_OK)
    {
        err = led_strip_clear(s_strip);
    }
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "Initialization failed: %s", esp_err_to_name(err));
        if (s_strip != NULL)
        {
            led_strip_del(s_strip);
            s_strip = NULL;
        }
        vSemaphoreDelete(s_lock);
        s_lock = NULL;
        return PROJECT_ERR_IO;
    }
    ESP_LOGI(TAG, "%d WS2812 LED(s), GPIO %d", CONFIG_PROJECT_WS2812_COUNT,
             CONFIG_PROJECT_WS2812_GPIO);
    return PROJECT_OK;
}

project_status_t project_ws2812_set_rgb(uint8_t red, uint8_t green, uint8_t blue,
                                      uint8_t brightness)
{
    if (s_strip == NULL)
    {
        return PROJECT_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    for (uint32_t i = 0; i < CONFIG_PROJECT_WS2812_COUNT && err == ESP_OK; ++i)
    {
        err = led_strip_set_pixel(s_strip, i, (uint32_t)red * brightness / 255,
                                 (uint32_t)green * brightness / 255,
                                 (uint32_t)blue * brightness / 255);
    }
    if (err == ESP_OK)
    {
        err = led_strip_refresh(s_strip);
    }
    xSemaphoreGive(s_lock);
    return err == ESP_OK ? PROJECT_OK : PROJECT_ERR_IO;
}
