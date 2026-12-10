#ifndef DESK_COMPANION_GRAPHICS_PORT_H
#define DESK_COMPANION_GRAPHICS_PORT_H

#include <stdbool.h>
#include <stdint.h>

/* Impl 绑定 LVGL 任务锁；接口不暴露屏幕、触摸或 RTOS 句柄。 */

/**
 * @brief 图形端口（依赖注入契约）。
 *
 * lock 成功返回 true，调用方随后必须配对调用 unlock；
 * 典型用法是所有 LVGL 操作都在锁内完成。
 */
typedef struct
{
    bool (*lock)(uint32_t timeout_ms);
    void (*unlock)(void);
    /* 调用方持图形锁时确保相机页和返回后的状态页均保持横屏。 */
    bool (*set_camera_landscape)(bool landscape);
} graphics_port_t;

#endif
