#ifndef DESK_COMPANION_AFE_H
#define DESK_COMPANION_AFE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "Desk_Companion_status.h"

/* ESP-SR 私有 port：公开接口只包含项目类型，原厂模型/AFE 句柄不向上泄漏。 */
desk_companion_status_t desk_companion_afe_init(size_t *feed_samples);
desk_companion_status_t desk_companion_afe_feed(const int16_t *mic_reference);
/* samples 指向的音频在下一次 fetch 前有效；超时返回 TIMEOUT。 */
desk_companion_status_t desk_companion_afe_fetch(const int16_t **samples, size_t *count,
                                               bool *wake_detected, uint32_t timeout_ms);
/* 只能由 fetch 任务调用，避免与 WakeNet 检测并发修改模型状态。 */
void desk_companion_afe_set_wake_enabled(bool enabled);
/* 必须等 feed/fetch 任务全部退出后再销毁。 */
void desk_companion_afe_deinit(void);

#endif
