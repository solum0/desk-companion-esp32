#ifndef DESK_COMPANION_DEVICE_STATE_H
#define DESK_COMPANION_DEVICE_STATE_H

#include <stdbool.h>
#include <stdint.h>

typedef enum
{
    DESK_DEVICE_STOPPED,
    DESK_DEVICE_CONNECTING,
    DESK_DEVICE_IDLE, /* 音频就绪、等待语音唤醒。 */
    DESK_DEVICE_WAKING,
    DESK_DEVICE_LISTENING,
    DESK_DEVICE_THINKING, /* 后端已识别本轮文字，等待模型回复。 */
    DESK_DEVICE_SPEAKING,
    DESK_DEVICE_RESUMING, /* 播放已排空，准备恢复本轮对话录音，不属于空闲。 */
    DESK_DEVICE_CAMERA_PREVIEW,
    DESK_DEVICE_MONITOR_STARTING,
    DESK_DEVICE_MONITORING,
    DESK_DEVICE_MONITOR_STOPPING,
    DESK_DEVICE_RINGING,
    DESK_DEVICE_PROVISIONING,
    DESK_DEVICE_UPDATING,
    DESK_DEVICE_STOPPING,
    DESK_DEVICE_STATE_COUNT,
} desk_device_state_t;

typedef enum
{
    DESK_DEVICE_EVENT_START,
    DESK_DEVICE_EVENT_WAKE,
    DESK_DEVICE_EVENT_LISTEN,
    DESK_DEVICE_EVENT_THINK,
    DESK_DEVICE_EVENT_TTS_START,
    DESK_DEVICE_EVENT_TTS_DRAINED,
    DESK_DEVICE_EVENT_DIALOGUE_END,
    DESK_DEVICE_EVENT_AUDIO_RESET,
    DESK_DEVICE_EVENT_PREVIEW_OPEN,
    DESK_DEVICE_EVENT_PREVIEW_CLOSED,
    DESK_DEVICE_EVENT_PREVIEW_CANCEL,
    DESK_DEVICE_EVENT_MONITOR_START,
    DESK_DEVICE_EVENT_MONITOR_READY,
    DESK_DEVICE_EVENT_MONITOR_STOP,
    DESK_DEVICE_EVENT_MONITOR_STOPPED,
    DESK_DEVICE_EVENT_RING_START,
    DESK_DEVICE_EVENT_RING_END,
    DESK_DEVICE_EVENT_PROVISION_REQUEST,
    DESK_DEVICE_EVENT_PROVISION_STARTED,
    DESK_DEVICE_EVENT_PROVISION_END,
    DESK_DEVICE_EVENT_OTA_BEGIN,
    DESK_DEVICE_EVENT_OTA_END,
    DESK_DEVICE_EVENT_STOP,
    DESK_DEVICE_EVENT_STOPPED,
    DESK_DEVICE_EVENT_COUNT,
} desk_device_event_t;

/* 资源事实由 App 生命周期任务提供，状态机不操作网络、音频或相机驱动。 */
typedef struct
{
    bool ready;
    bool media_released; /* 没有音频停止、预览资源或尚未退出的监控任务。 */
    bool camera_ready;
    bool provisioning; /* 已有 BLE 二维码时不接受新的业务请求。 */
} desk_device_context_t;

/* 业务模式互斥；响铃下保留 WAKING 子状态，结束响铃后继续处理唤醒。 */
typedef struct
{
    desk_device_state_t activity;
    desk_device_state_t dialogue;
    desk_device_state_t preview_dialogue; /* UI 打开失败时恢复尚未停止的原对话。 */
    uint32_t generation;
} desk_device_fsm_t;

/* 模型为标准 C；所有共享实例的调用由 App 同一把状态锁串行化。 */
void desk_device_fsm_init(desk_device_fsm_t *fsm);
desk_device_state_t desk_device_fsm_get_state(const desk_device_fsm_t *fsm,
                                             const desk_device_context_t *context);
bool desk_device_fsm_dispatch(desk_device_fsm_t *fsm, desk_device_event_t event,
                               const desk_device_context_t *context);
bool desk_device_fsm_can(const desk_device_fsm_t *fsm, desk_device_event_t event,
                         const desk_device_context_t *context);
bool desk_device_fsm_wake_pending(const desk_device_fsm_t *fsm);
bool desk_device_fsm_conversation_active(const desk_device_fsm_t *fsm);
const char *desk_device_state_name(desk_device_state_t state);

#endif
