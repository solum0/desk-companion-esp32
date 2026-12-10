/*
 * I2S 适配实现（ESP32-S3）。
 *
 * 对上只暴露 core_i2s_* 契约：TX 为 Philips 标准 16 bit，声道可配置，
 * PDM RX 为 16 bit 单声道。MCU 句柄与原厂类型全部收敛在本文件内部。
 */
#include "Desk_Companion_core_i2s.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "Desk_Companion_core_status.h"
#include "driver/i2s_std.h"
#include "driver/i2s_pdm.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"

/* 通道包装：保存原厂句柄与状态，便于做参数校验和方向检查。 */
struct core_i2s_channel
{
    i2s_chan_handle_t channel;
    bool enabled;
    bool transmit;
    core_i2s_dma_callback_t dma_callback;
    void *dma_context;
};

static bool core_i2s_dma_complete(i2s_chan_handle_t channel, i2s_event_data_t *event, void *context)
{
    (void)channel;
    core_i2s_handle_t instance = context;
    return instance->dma_callback((const int16_t *)event->dma_buf,
                                  event->size / sizeof(int16_t), esp_timer_get_time(),
                                  instance->dma_context);
}

/**
 * @brief 创建并初始化一个 I2S 通道（transmit 决定 TX / PDM RX）。
 *
 * 失败时销毁已分配的资源，不把半成品句柄交给上层。
 */
static desk_companion_status_t create_channel(const core_i2s_config_t *config,
                                    core_i2s_handle_t *handle, bool transmit)
{
    if (config == NULL || handle == NULL || config->sample_rate == 0 || config->channels > 2)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    *handle = NULL;
    /* DMA ISR 会读取回调契约，包装句柄不能在内部 RAM 不足时回退到 PSRAM。 */
    core_i2s_handle_t instance = heap_caps_calloc(1, sizeof(*instance), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (instance == NULL)
    {
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    instance->transmit = transmit;
    instance->dma_callback = config->dma_callback;
    instance->dma_context = config->dma_context;
    /* 统一以主机模式分配：仅申请 TX 或 RX 单向通道，避免占用另一方向资源。 */
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(config->port, I2S_ROLE_MASTER);
    /* 缺帧时自动输出静音，避免 DMA 反复播放上一缓冲区。 */
    channel.auto_clear_after_cb = transmit;
    if (config->dma_frame_samples != 0)
    {
        channel.dma_frame_num = config->dma_frame_samples;
        channel.dma_desc_num = config->dma_buffer_count == 0 ? 4 : config->dma_buffer_count;
    }
    esp_err_t status = i2s_new_channel(&channel,
                                       transmit ? &instance->channel : NULL,
                                       transmit ? NULL : &instance->channel);
    if (status == ESP_OK && transmit)
    {
        /* 播放：Philips 标准格式、16 bit；MCLK 与 DIN 未使用。 */
        i2s_std_config_t standard = {
            .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(config->sample_rate),
            .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                           config->channels == 1 ? I2S_SLOT_MODE_MONO : I2S_SLOT_MODE_STEREO),
            .gpio_cfg = {
                .mclk = I2S_GPIO_UNUSED,
                .bclk = config->clock_pin,
                .ws = config->word_select_pin,
                .dout = config->data_pin,
                .din = I2S_GPIO_UNUSED,
            },
        };
        status = i2s_channel_init_std_mode(instance->channel, &standard);
    }
    else if (status == ESP_OK)
    {
        /* 采集：PDM 接收模式、16 bit、单声道，只需 CLK 与 DIN 两根信号。 */
        i2s_pdm_rx_config_t pdm = {
            .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(config->sample_rate),
            .slot_cfg = I2S_PDM_RX_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                      I2S_SLOT_MODE_MONO),
            .gpio_cfg = {.clk = config->clock_pin, .din = config->data_pin},
        };
        status = i2s_channel_init_pdm_rx_mode(instance->channel, &pdm);
    }
    if (status == ESP_OK && instance->dma_callback != NULL)
    {
        const i2s_event_callbacks_t callbacks = {
            .on_sent = transmit ? core_i2s_dma_complete : NULL,
            .on_recv = transmit ? NULL : core_i2s_dma_complete,
        };
        status = i2s_channel_register_event_callback(instance->channel, &callbacks, instance);
    }
    if (status != ESP_OK)
    {
        core_i2s_destroy(instance);
        return core_status_from_esp(status);
    }
    *handle = instance;
    return DESK_COMPANION_STATUS_OK;
}

/**
 * @brief 创建 I2S 标准发送通道（Philips 16 bit 双声道）。
 */
desk_companion_status_t core_i2s_tx_create(const core_i2s_config_t *config, core_i2s_handle_t *handle)
{
    return create_channel(config, handle, true);
}

/**
 * @brief 创建 I2S PDM 接收通道（16 bit 单声道）。
 */
desk_companion_status_t core_i2s_pdm_rx_create(const core_i2s_config_t *config, core_i2s_handle_t *handle)
{
    return create_channel(config, handle, false);
}

/**
 * @brief 使能通道（进入运行态）；已使能时返回 DESK_COMPANION_STATUS_INVALID_STATE。
 */
desk_companion_status_t core_i2s_enable(core_i2s_handle_t handle)
{
    if (handle == NULL || handle->enabled)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    desk_companion_status_t status = core_status_from_esp(i2s_channel_enable(handle->channel));
    if (status == DESK_COMPANION_STATUS_OK)
    {
        handle->enabled = true;
    }
    return status;
}

/**
 * @brief 禁用通道；未使能时返回 DESK_COMPANION_STATUS_INVALID_STATE。
 */
desk_companion_status_t core_i2s_disable(core_i2s_handle_t handle)
{
    if (handle == NULL || !handle->enabled)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    desk_companion_status_t status = core_status_from_esp(i2s_channel_disable(handle->channel));
    if (status == DESK_COMPANION_STATUS_OK)
    {
        handle->enabled = false;
    }
    return status;
}

desk_companion_status_t core_i2s_cancel_tx(core_i2s_handle_t handle)
{
    if (handle == NULL || !handle->transmit || !handle->enabled)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    desk_companion_status_t status = core_i2s_disable(handle);
    if (status != DESK_COMPANION_STATUS_OK)
    {
        return status;
    }
    i2s_chan_info_t info;
    esp_err_t error = i2s_channel_get_info(handle->channel, &info);
    if (error != ESP_OK)
    {
        return core_status_from_esp(error);
    }
    /* READY 状态下覆盖所有 DMA，不能只 reset 软件队列后重新播放旧尾音。 */
    const uint8_t silence[320] = {0};
    size_t total = 0;
    while (total < info.total_dma_buf_size)
    {
        size_t wanted = info.total_dma_buf_size - total;
        if (wanted > sizeof(silence))
        {
            wanted = sizeof(silence);
        }
        size_t loaded = 0;
        error = i2s_channel_preload_data(handle->channel, silence, wanted, &loaded);
        if (error != ESP_OK || loaded != wanted)
        {
            return error != ESP_OK ? core_status_from_esp(error) : DESK_COMPANION_STATUS_IO;
        }
        total += loaded;
    }
    return core_i2s_enable(handle);
}

/**
 * @brief 阻塞写音频数据；仅对 TX 通道有效，RX 通道调用返回 DESK_COMPANION_STATUS_INVALID_STATE。
 * @param written 实际写入字节数（短写由调用方判定）。
 */
desk_companion_status_t core_i2s_write(core_i2s_handle_t handle, const void *data, size_t length,
                            size_t *written, uint32_t timeout_ms)
{
    if (handle == NULL || !handle->enabled || !handle->transmit)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    if (data == NULL || length == 0 || written == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    *written = 0;
    return core_status_from_esp(i2s_channel_write(handle->channel, data, length,
                                                  written, timeout_ms));
}

/**
 * @brief 阻塞读音频数据；仅对 PDM RX 通道有效。
 * @param read 实际读到的字节数，可能小于 length（受 timeout 与数据到达量影响）。
 */
desk_companion_status_t core_i2s_read(core_i2s_handle_t handle, void *data, size_t length,
                           size_t *read, uint32_t timeout_ms)
{
    if (handle == NULL || !handle->enabled || handle->transmit)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    if (data == NULL || length == 0 || read == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    *read = 0;
    return core_status_from_esp(i2s_channel_read(handle->channel, data, length, read, timeout_ms));
}

void core_i2s_destroy(core_i2s_handle_t handle)
{
    if (handle == NULL)
    {
        return;
    }
    if (handle->channel != NULL)
    {
        if (handle->enabled)
        {
            (void)i2s_channel_disable(handle->channel);
        }
        (void)i2s_del_channel(handle->channel);
    }
    free(handle);
}
