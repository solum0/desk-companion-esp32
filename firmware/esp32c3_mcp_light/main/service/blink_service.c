#include "service/blink_service.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "blink_service";

#define BLINK_SERVICE_TASK_NAME "blink_service"
#define BLINK_SERVICE_TASK_STACK_SIZE 3072
#define BLINK_SERVICE_TASK_PRIORITY 5

static blink_service_config_t s_config;
static TaskHandle_t s_task_handle;

static void blink_service_task(void *argument)
{
    bool on = false;

    (void)argument;

    while (true) {
        esp_err_t err = s_config.on_tick(on, s_config.context);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "LED tick failed: %s", esp_err_to_name(err));
        }

        on = !on;
        vTaskDelay(pdMS_TO_TICKS(s_config.period_ms));
    }
}

esp_err_t blink_service_start(const blink_service_config_t *config)
{
    if (config == NULL || config->period_ms == 0 || config->on_tick == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (s_task_handle != NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    s_config = *config;
    if (xTaskCreate(blink_service_task,
                    BLINK_SERVICE_TASK_NAME,
                    BLINK_SERVICE_TASK_STACK_SIZE,
                    NULL,
                    BLINK_SERVICE_TASK_PRIORITY,
                    &s_task_handle) != pdPASS) {
        s_task_handle = NULL;
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}
