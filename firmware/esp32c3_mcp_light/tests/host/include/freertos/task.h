#pragma once
#include "FreeRTOS.h"
#include <stddef.h>
typedef void *TaskHandle_t;
static inline TickType_t xTaskGetTickCount(void)
{
    return 0;
}
static inline void vTaskDelay(TickType_t ticks)
{
    (void)ticks;
}
static inline int xTaskCreate(void (*task)(void *), const char *name, unsigned stack,
                              void *argument, unsigned priority, TaskHandle_t *handle)
{
    (void)task;
    (void)name;
    (void)stack;
    (void)argument;
    (void)priority;
    *handle = (void *)1;
    return pdPASS;
}
