#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef esp_err_t (*blink_service_tick_cb_t)(bool on, void *context);

typedef struct {
    uint32_t period_ms;
    blink_service_tick_cb_t on_tick;
    void *context;    // 传递状态(例如LED灯的pin,level)给回调函数
} blink_service_config_t;

/**
 * 启动周期任务。任务只负责调度，不依赖具体硬件。
 */
esp_err_t blink_service_start(const blink_service_config_t *config);
