#ifndef DESK_COMPANION_VOICE_H
#define DESK_COMPANION_VOICE_H

#include <stddef.h>
#include <stdint.h>
#include "Desk_Companion_status.h"

typedef enum
{
    DESK_VOICE_PAUSED,
    DESK_VOICE_WAKE_STANDBY,
    DESK_VOICE_LISTENING,
    DESK_VOICE_SPEAKING, /* 持续 AEC 和唤醒检测，暂停语音上传。 */
    DESK_VOICE_MONITOR, /* 实时监控上传，拥塞时丢弃旧帧以维持当前声音。 */
} desk_voice_mode_t;

typedef enum
{
    DESK_VOICE_WAKE_DETECTED,
    DESK_VOICE_PLAYBACK_DRAINED,
    DESK_VOICE_ERROR,
} desk_voice_event_t;

/* 数据仅在回调期间有效；encoded 在独立上传任务、event 在音频任务中调用。 */
typedef void (*desk_voice_encoded_callback_t)(const uint8_t *data, size_t length);
typedef void (*desk_voice_event_callback_t)(desk_voice_event_t event, uint32_t playback_generation);

desk_companion_status_t desk_companion_voice_start(desk_voice_encoded_callback_t encoded,
                                                   desk_voice_event_callback_t event);
desk_companion_status_t desk_companion_voice_stop(void);
void desk_companion_voice_set_mode(desk_voice_mode_t mode);
/* 播放音量为 0～100%，默认 50%；超出范围按 100% 处理，不影响麦克风。 */
void desk_companion_voice_set_volume(uint8_t percent);
uint8_t desk_companion_voice_get_volume(void);
/* flush/begin/finish 仅由 App 协议绑定调用，不操作原厂硬件接口。 */
void desk_companion_voice_flush(void);
uint32_t desk_companion_voice_begin_playback(void);
desk_companion_status_t desk_companion_voice_receive(const uint8_t *data, size_t length, uint32_t generation);
/* 本地 24 kHz / signed 16 bit / 单声道 PCM；每包最多 2048 个样本，返回前复制。 */
desk_companion_status_t desk_companion_voice_receive_pcm(const int16_t *samples, size_t count, uint32_t generation);
desk_companion_status_t desk_companion_voice_finish_playback(uint32_t generation);

#endif
