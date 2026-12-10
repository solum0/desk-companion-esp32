#ifndef DESK_COMPANION_CAMERA_MONITOR_H
#define DESK_COMPANION_CAMERA_MONITOR_H

#include <stddef.h>
#include <stdint.h>
#include "Desk_Companion_status.h"

typedef enum {
    DESK_CAMERA_MONITOR_READY,
    DESK_CAMERA_MONITOR_ERROR,
} desk_camera_monitor_event_t;

typedef struct
{
    uint32_t lock_wait_us;
    /* SDK 调用包括内部锁、协议封装与 WebSocket/TLS 写入，不等于接收端延迟。 */
    uint32_t sdk_send_us;
} desk_camera_monitor_send_timing_t;

/* 发送回调在相机任务中运行，必须同步发送，并填写本次分片的计时。 */
typedef desk_companion_status_t (*desk_camera_monitor_send_t)(const uint8_t *data, size_t length,
                                                             desk_camera_monitor_send_timing_t *timing);
typedef void (*desk_camera_monitor_event_callback_t)(desk_camera_monitor_event_t event);

desk_companion_status_t desk_camera_monitor_start(desk_camera_monitor_send_t send,
                                                   desk_camera_monitor_event_callback_t event);
desk_companion_status_t desk_camera_monitor_stop(void);

#endif
