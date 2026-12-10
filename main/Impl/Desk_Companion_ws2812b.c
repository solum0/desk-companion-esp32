/* WS2812B 状态灯：GPIO12，RMT 驱动，GRB 顺序。 */
#include "Desk_Companion_ws2812b.h"

#include <stdint.h>

#include "Desk_Companion_board_pins.h"
#include "Desk_Companion_core_status.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "led_strip.h"
#include "led_strip_rmt.h"

#define WS2812B_FRAME_MS 20
#define WS2812B_HALF_CYCLE_STEPS 50U
/* 限制绿色峰值亮度，避免状态灯长时间过亮。 */
#define WS2812B_PEAK_GREEN 64U

static const char *TAG = "ws2812b";
static led_strip_handle_t s_strip;
static TaskHandle_t s_breathing_task;
static SemaphoreHandle_t s_breathing_done;

static esp_err_t ws2812b_set_color(uint8_t red, uint8_t green, uint8_t blue)
{
    for (uint32_t index = 0; index < BOARD_WS2812_LED_COUNT; ++index)
    {
        esp_err_t error = led_strip_set_pixel(s_strip, index, red, green, blue);
        if (error != ESP_OK)
        {
            return error;
        }
    }
    return led_strip_refresh(s_strip);
}

static void ws2812b_breathing_task(void *argument)
{
    SemaphoreHandle_t done = (SemaphoreHandle_t)argument;
    uint32_t phase = 0;
    for (;;)
    {
        uint32_t level = phase <= WS2812B_HALF_CYCLE_STEPS ?
                         phase : 2U * WS2812B_HALF_CYCLE_STEPS - phase;
        /* 二次亮度曲线让低亮度阶段变化更缓和，两颗灯珠使用同一帧。 */
        uint8_t green = (uint8_t)(WS2812B_PEAK_GREEN * level * level /
                                 (WS2812B_HALF_CYCLE_STEPS * WS2812B_HALF_CYCLE_STEPS));
        esp_err_t error = ws2812b_set_color(0, green, 0);
        if (error != ESP_OK)
        {
            ESP_LOGE(TAG, "Breathing refresh failed: %s", esp_err_to_name(error));
            esp_err_t cleared = led_strip_clear(s_strip);
            if (cleared != ESP_OK)
            {
                ESP_LOGW(TAG, "Clear after refresh failure: %s", esp_err_to_name(cleared));
            }
            /* 保留任务句柄有效性，等待控制方通知后再确认退出。 */
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            break;
        }
        phase = (phase + 1U) % (2U * WS2812B_HALF_CYCLE_STEPS);
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(WS2812B_FRAME_MS)) != 0)
        {
            break;
        }
    }
    /* 确认后不再访问灯带或信号量，控制方此时才能释放这些资源。 */
    xSemaphoreGive(done);
    vTaskDelete(NULL);
}

static void ws2812b_stop_breathing(void)
{
    if (s_breathing_task == NULL)
    {
        return;
    }
    xTaskNotifyGive(s_breathing_task);
    xSemaphoreTake(s_breathing_done, portMAX_DELAY);
    s_breathing_task = NULL;
    vSemaphoreDelete(s_breathing_done);
    s_breathing_done = NULL;
}

desk_companion_status_t ws2812b_init(void)
{
    if (s_strip != NULL)
    {
        return DESK_COMPANION_STATUS_OK;
    }
    const led_strip_config_t strip_config = {
        .strip_gpio_num = BOARD_WS2812_DATA_GPIO,
        .max_leds = BOARD_WS2812_LED_COUNT,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
    };
    const led_strip_rmt_config_t rmt_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
        .mem_block_symbols = 64,
        .flags.with_dma = true,
    };
    esp_err_t error = led_strip_new_rmt_device(&strip_config, &rmt_config, &s_strip);
    if (error != ESP_OK)
    {
        return core_status_from_esp(error);
    }
    /* 无 ACK 时也明确发送熄灯帧，清除灯珠可能保留的上次颜色。 */
    error = led_strip_clear(s_strip);
    if (error != ESP_OK)
    {
        ws2812b_deinit();
    }
    return core_status_from_esp(error);
}

desk_companion_status_t ws2812b_start_breathing(void)
{
    if (s_strip == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    if (s_breathing_task != NULL)
    {
        return DESK_COMPANION_STATUS_OK;
    }
    s_breathing_done = xSemaphoreCreateBinary();
    if (s_breathing_done == NULL)
    {
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    if (xTaskCreate(ws2812b_breathing_task, "ws2812_breathe", 3072, s_breathing_done,
                    tskIDLE_PRIORITY + 1, &s_breathing_task) != pdPASS)
    {
        s_breathing_task = NULL;
        vSemaphoreDelete(s_breathing_done);
        s_breathing_done = NULL;
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    ESP_LOGI(TAG, "Green breathing started: GPIO%d, %d LEDs, period about 2000 ms",
             BOARD_WS2812_DATA_GPIO, BOARD_WS2812_LED_COUNT);
    return DESK_COMPANION_STATUS_OK;
}

void ws2812b_on(void)
{
    if (s_strip == NULL)
    {
        return;
    }
    ws2812b_stop_breathing();
    esp_err_t error = ws2812b_set_color(255, 255, 255);
    if (error != ESP_OK)
    {
        ESP_LOGW(TAG, "Set white failed: %s", esp_err_to_name(error));
    }
}

void ws2812b_off(void)
{
    if (s_strip == NULL)
    {
        return;
    }
    ws2812b_stop_breathing();
    esp_err_t error = led_strip_clear(s_strip);
    if (error != ESP_OK)
    {
        ESP_LOGW(TAG, "Clear failed: %s", esp_err_to_name(error));
    }
}

void ws2812b_deinit(void)
{
    if (s_strip == NULL)
    {
        return;
    }
    ws2812b_off();
    esp_err_t error = led_strip_del(s_strip);
    if (error != ESP_OK)
    {
        ESP_LOGW(TAG, "Delete failed: %s", esp_err_to_name(error));
        return;
    }
    s_strip = NULL;
}








