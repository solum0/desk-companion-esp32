#ifndef DESK_COMPANION_CAMERA_PREVIEW_H
#define DESK_COMPANION_CAMERA_PREVIEW_H

#include <stdbool.h>
#include "Desk_Companion_graphics_port.h"
#include "Desk_Companion_status.h"

typedef enum
{
    DESK_CAMERA_OPEN_REQUESTED,
    DESK_CAMERA_CLOSED, /* 摄像头和图像缓冲已释放，允许 App 恢复音频。 */
} desk_camera_event_t;

/* 回调可能在图形任务或采集任务中执行，只提交事件，不阻塞启停音频。 */
typedef void (*desk_camera_event_callback_t)(desk_camera_event_t event);

desk_companion_status_t desk_camera_preview_start(const graphics_port_t *graphics,
                                                 desk_camera_event_callback_t event);
/* App 在音频任务及 I2S 完全停止后通知，解除相机初始化等待。 */
void desk_camera_preview_audio_stopped(void);
/* open/close 仅操作 UI 和请求标志，调用方必须持有图形锁。 */
void desk_camera_preview_open(void);
void desk_camera_preview_close(void);
/* 等待采集任务退出后才释放图像、UI 与事件组；超时可重试。 */
desk_companion_status_t desk_camera_preview_stop(void);

#endif
