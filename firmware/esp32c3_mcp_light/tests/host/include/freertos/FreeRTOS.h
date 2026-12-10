#pragma once
/* 仅用于主机协议测试：不启动 RTOS 线程，硬件写入由测试夹具记录。 */
#include <stdint.h>
typedef uint32_t TickType_t;
#define portMAX_DELAY UINT32_MAX
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define pdPASS 1
