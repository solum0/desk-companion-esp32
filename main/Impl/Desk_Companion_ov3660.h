#if !defined(DESK_COMPANION_OV3660_H)
#define DESK_COMPANION_OV3660_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "Desk_Companion_status.h"

/**
 * @brief 一帧图像的只读视图。
 *
 * data/length 指向驱动内部 DMA 缓冲，生命周期由 ov3660_capture/ov3660_release_frame 管理；
 * private_handle 是原厂帧缓冲句柄，仅供 Impl 内部归还使用，上层不应解读。
 */
typedef struct
{
    const uint8_t *data;
    size_t length;
    uint16_t width;
    uint16_t height;
    void *private_handle;
} ov3660_frame_t;

/** @brief 初始化 FPC3 OV3660，输出 RGB565 240x320 图像。 */
desk_companion_status_t ov3660_init(void);

/** @brief 监控模式：以 JPEG/QVGA、三个帧缓冲初始化。 */
desk_companion_status_t ov3660_init_monitor(void);

/** @brief 获取一帧图像；使用完成后必须调用 ov3660_release_frame()。 */
desk_companion_status_t ov3660_capture(ov3660_frame_t *frame);

/**
 * @brief 诊断传感器寄存器并连续取帧，不进行图像转换或显示。
 *
 * 先排空队列并预热 2 秒，再测量 duration_ms（1～60 秒）。支持 RGB565 和 JPEG。
 * 调用方必须是摄像头的唯一消费者；keep_running 可取消测试，NULL 表示不取消。
 * 结果通过日志输出，时间戳来自驱动开始采集的时刻，不是独立 VSYNC 测量。
 */
desk_companion_status_t ov3660_measure_capture(uint32_t duration_ms, bool (*keep_running)(void));

/** @brief 归还由 ov3660_capture() 获取的帧缓冲区。 */
void ov3660_release_frame(ov3660_frame_t *frame);

/** @brief 关闭摄像头并释放帧缓冲区和 DMA 资源。 */
void ov3660_deinit(void);

#endif // DESK_COMPANION_OV3660_H
