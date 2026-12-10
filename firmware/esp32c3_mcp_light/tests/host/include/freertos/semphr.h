#pragma once
#include "FreeRTOS.h"
typedef void *SemaphoreHandle_t;
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    return (void *)1;
}
static inline int xSemaphoreTake(SemaphoreHandle_t handle, TickType_t timeout)
{
    (void)handle;
    (void)timeout;
    return 1;
}
static inline int xSemaphoreGive(SemaphoreHandle_t handle)
{
    (void)handle;
    return 1;
}
static inline void vSemaphoreDelete(SemaphoreHandle_t handle)
{
    (void)handle;
}
