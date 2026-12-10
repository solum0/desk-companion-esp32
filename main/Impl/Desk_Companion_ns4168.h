#ifndef DESK_COMPANION_NS4168_H
#define DESK_COMPANION_NS4168_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "Desk_Companion_status.h"

/*
 * NS4168 功放公开接口：I2S1 输出，24 kHz/16 bit/单声道。
 * 静音通过 PCA9557 的 PA_CTRL 实现，因此需在 pca9557_board_init() 之后使用。
 */

/** @brief 初始化 U13 NS4168 的 I2S1 播放通道，24 kHz/16 bit/单声道。 */
desk_companion_status_t ns4168_init(void);

/** @brief 启用通道并上电功放；重复调用返回 DESK_COMPANION_STATUS_OK。 */
desk_companion_status_t ns4168_open(void);

/**
 * @brief 阻塞写入 24 kHz/16 bit 单声道 PCM，最多等待 1000 ms。
 *
 * 内部持通道互斥锁，可与其它播放源并发调用（实际串行执行）。
 */
desk_companion_status_t ns4168_write(const uint8_t *data, size_t length);

/** @brief 静音开关；未调用 ns4168_open() 时为空操作。 */
void ns4168_set_mute(bool muted);

/** @brief 静音并清空 I2S DMA，取消旧回答；保持通道可用于下一次播放。 */
desk_companion_status_t ns4168_cancel(void);

/* 按麦克风帧的 DMA 时间戳取实际输出参考；最多 160 个样本。
 * delay_ms 用于上板调整相对延迟，缺失部分补零，返回匹配的样本数。 */
size_t ns4168_read_reference(int16_t *samples, size_t count, int64_t mic_end_time_us,
                             uint32_t delay_ms);

/** @brief 关闭功放并释放 I2S 通道。 */
void ns4168_deinit(void);

#endif // DESK_COMPANION_NS4168_H
