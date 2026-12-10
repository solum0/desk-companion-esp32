#ifndef DESK_COMPANION_DIAGNOSTICS_PORT_H
#define DESK_COMPANION_DIAGNOSTICS_PORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "Desk_Companion_status.h"

typedef enum
{
    DESK_DIAGNOSTIC_DISPLAY,
    DESK_DIAGNOSTIC_I2C,
    DESK_DIAGNOSTIC_CAMERA,
    DESK_DIAGNOSTIC_MICROPHONE,
    DESK_DIAGNOSTIC_AFE,
    DESK_DIAGNOSTIC_SPEAKER,
    DESK_DIAGNOSTIC_EXPRESSION,
    DESK_DIAGNOSTIC_STORAGE,
    DESK_DIAGNOSTIC_COUNT,
} desk_diagnostic_item_t;

/* 启动诊断独占器件；必须早于语音、相机和业务任务启动。 */
desk_companion_status_t desk_diagnostics_check(desk_diagnostic_item_t item,
                                               char *detail, size_t capacity);
uint32_t desk_diagnostics_now_ms(void);
void desk_diagnostics_delay_ms(uint32_t milliseconds);
/* 工作任务未安全退出时，禁止重试或启动普通业务，保留其引用的资源。 */
bool desk_diagnostics_can_resume(void);

#endif
