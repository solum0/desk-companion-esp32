#ifndef DESK_COMPANION_CORE_I2S_H
#define DESK_COMPANION_CORE_I2S_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "Desk_Companion_status.h"

/* TX 为 Philips 16 bit，声道由配置选择；PDM RX 为 16 bit 单声道 PCM。 */

/** @brief 不透明通道句柄（内部包装原厂 i2s_chan_handle_t）。 */
typedef struct core_i2s_channel *core_i2s_handle_t;

/* DMA 完成回调运行在 ISR：缓冲只在回调内有效，返回是否需要唤醒任务。
 * end_time_us 是该块输出/采集完成的单调时钟时间，不是软件 write/read 的时间。 */
typedef bool (*core_i2s_dma_callback_t)(const int16_t *samples, size_t count,
                                      int64_t end_time_us, void *context);

/**
 * @brief 通道配置。
 * @note PDM RX 不使用 word_select_pin，传 -1 即可。
 */
typedef struct
{
    int port;                /**< I2S 端口号（0 或 1）。 */
    int clock_pin;           /**< BCLK（PDM RX 为 CLK）。 */
    int word_select_pin;     /**< LRCLK（WS）。 */
    int data_pin;            /**< DOUT（PDM RX 为 DIN）。 */
    uint32_t sample_rate;    /**< 采样率（Hz）。 */
    uint8_t channels;        /**< TX 声道数（1/2，0 沿用双声道）；RX 固定单声道。 */
    uint16_t dma_frame_samples; /**< 0 使用 IDF 默认块长。 */
    uint8_t dma_buffer_count; /**< 0 沿用本项目 4 块；播放可独立增加容量。 */
    core_i2s_dma_callback_t dma_callback;
    void *dma_context;
} core_i2s_config_t;

/** @brief 创建标准 TX 通道。 */
desk_companion_status_t core_i2s_tx_create(const core_i2s_config_t *config, core_i2s_handle_t *handle);

/** @brief 创建 PDM RX 通道。 */
desk_companion_status_t core_i2s_pdm_rx_create(const core_i2s_config_t *config, core_i2s_handle_t *handle);

/** @brief 使能通道。 */
desk_companion_status_t core_i2s_enable(core_i2s_handle_t handle);

/** @brief 禁用通道。 */
desk_companion_status_t core_i2s_disable(core_i2s_handle_t handle);

/** @brief 停止 TX、清空所有 DMA 缓冲并重新启用；调用方必须串行化写入。 */
desk_companion_status_t core_i2s_cancel_tx(core_i2s_handle_t handle);

/** @brief 阻塞写（仅 TX）。 */
desk_companion_status_t core_i2s_write(core_i2s_handle_t handle, const void *data, size_t length,
                            size_t *written, uint32_t timeout_ms);

/** @brief 阻塞读（仅 PDM RX）。 */
desk_companion_status_t core_i2s_read(core_i2s_handle_t handle, void *data, size_t length,
                           size_t *read, uint32_t timeout_ms);

/** 调用者须先停止所有读写；销毁时自动关闭已启用的通道。 */
void core_i2s_destroy(core_i2s_handle_t handle);

#endif
