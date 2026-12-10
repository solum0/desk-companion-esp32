#ifndef DESK_COMPANION_LMD2718_H
#define DESK_COMPANION_LMD2718_H

#include <stddef.h>
#include <stdint.h>
#include "Desk_Companion_status.h"

/** @brief 初始化 U14 PDM 麦克风，在 I2S0 上输出 16 kHz/16 bit 单声道 PCM。 */
desk_companion_status_t lmd2718_init(void);
desk_companion_status_t lmd2718_read(uint8_t *data, size_t length, size_t *bytes_read);

#define LMD2718_FRAME_SAMPLES 160
typedef struct
{
    int64_t end_time_us;
    uint32_t sequence;
    int16_t samples[LMD2718_FRAME_SAMPLES];
} lmd2718_frame_t;

/* AEC 采集通路：在 DMA 完成时复制 PCM 并打时间戳，积压时丢弃最旧帧。
 * 同一会话不能混用 read_frame 与 read；调用方用 sequence 检测采集断帧。 */
desk_companion_status_t lmd2718_read_frame(lmd2718_frame_t *frame, uint32_t timeout_ms);
void lmd2718_deinit(void);

#endif // DESK_COMPANION_LMD2718_H
