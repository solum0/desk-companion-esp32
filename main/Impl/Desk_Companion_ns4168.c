/*
 * NS4168 功放：I2S1 标准（Philips）16 bit 单声道 24 kHz 输出。
 * 静音由 PCA9557 P1（PA_CTRL）控制，I2S 通道本身不负责关断功放电源。
 */
#include "Desk_Companion_ns4168.h"

#include "Desk_Companion_board_pins.h"
#include "Desk_Companion_pca9557_board.h"
#include "Desk_Companion_core_i2s.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include <string.h>

#define TAG "ns4168"

/* I2S 通道与写入互斥锁；多个调用方共用同一通道。 */
static core_i2s_handle_t s_tx;
static SemaphoreHandle_t s_mutex;
static bool s_open;

#define SPEAKER_SAMPLE_RATE_HZ 24000
#define REFERENCE_FRAME_SAMPLES 360 /* 24 kHz 的 15 ms 播放 DMA 块。 */
#define REFERENCE_READ_SAMPLES 160 /* 麦克风仍按 10 ms 获取参考。 */
#define REFERENCE_HISTORY_FRAMES 24 /* 360 ms 历史覆盖延迟与回声尾音。 */
#define REFERENCE_TIMESTAMP_JITTER_US 250 /* TX 回调时间戳的块间抖动，不代表 DMA 音频断流。 */
typedef struct
{
    int64_t end_time_us;
    int16_t samples[REFERENCE_FRAME_SAMPLES];
} playback_reference_t;

static playback_reference_t *s_reference;
static size_t s_reference_head;
static size_t s_reference_count;
static bool s_muted = true;
static portMUX_TYPE s_reference_lock = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_reference_ready;

static bool speaker_dma_complete(const int16_t *samples, size_t count,
                                 int64_t end_time_us, void *context)
{
    (void)context;
    if (count != REFERENCE_FRAME_SAMPLES)
    {
        return false;
    }
    portENTER_CRITICAL_ISR(&s_reference_lock);
    playback_reference_t *frame = &s_reference[s_reference_head];
    frame->end_time_us = end_time_us;
    if (s_muted)
    {
        memset(frame->samples, 0, sizeof(frame->samples));
    }
    else
    {
        /* IDF 在 on_sent 返回之后自动清零 DMA，这里复制的是已经实际输出的数据。 */
        memcpy(frame->samples, samples, sizeof(frame->samples));
    }
    s_reference_head = (s_reference_head + 1) % REFERENCE_HISTORY_FRAMES;
    if (s_reference_count < REFERENCE_HISTORY_FRAMES)
    {
        ++s_reference_count;
    }
    portEXIT_CRITICAL_ISR(&s_reference_lock);
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(s_reference_ready, &wake);
    return wake == pdTRUE;
}

size_t ns4168_read_reference(int16_t *samples, size_t count, int64_t mic_end_time_us,
                             uint32_t delay_ms)
{
    if (samples == NULL || count == 0 || count > REFERENCE_READ_SAMPLES)
    {
        return 0;
    }
    memset(samples, 0, count * sizeof(int16_t));
    if (s_reference == NULL || s_reference_ready == NULL)
    {
        return 0;
    }
    int64_t end_us = mic_end_time_us - (int64_t)delay_ms * 1000;
    /* RX 的 10 ms 与 TX 的 15 ms DMA 边界不同；等待覆盖该麦克风块的 TX 完成事件，
     * 而不是把尚在排队的解码 PCM 当作已经播放的参考。 */
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(20);
    for (;;)
    {
        portENTER_CRITICAL(&s_reference_lock);
        int64_t newest = s_reference_count == 0 ? 0 :
            s_reference[(s_reference_head + REFERENCE_HISTORY_FRAMES - 1) % REFERENCE_HISTORY_FRAMES].end_time_us;
        portEXIT_CRITICAL(&s_reference_lock);
        int32_t left = (int32_t)(deadline - xTaskGetTickCount());
        if (newest >= end_us || left <= 0)
        {
            break;
        }
        xSemaphoreTake(s_reference_ready, (TickType_t)left);
    }
    /* AFE 仍接收 16 kHz；用六倍微秒同时表示 16/24 kHz 采样时刻。
     * 逐 DMA 块按绝对时间对齐，避免两个 I2S 端口的小幅时钟偏差长期积累。 */
    const int64_t mic_period = 375;
    const int64_t speaker_period = 250;
    int64_t start = end_us * 6 - (int64_t)count * mic_period;
    bool covered[REFERENCE_READ_SAMPLES] = {false};
    size_t matched = 0;
    portENTER_CRITICAL(&s_reference_lock);
    size_t oldest = (s_reference_head + REFERENCE_HISTORY_FRAMES - s_reference_count) % REFERENCE_HISTORY_FRAMES;
    for (size_t block = 0; block < s_reference_count; ++block)
    {
        const playback_reference_t *frame = &s_reference[(oldest + block) % REFERENCE_HISTORY_FRAMES];
        int64_t block_end = frame->end_time_us * 6;
        int64_t block_start = block_end - REFERENCE_FRAME_SAMPLES * speaker_period;
        if (block > 0)
        {
            const playback_reference_t *previous =
                &s_reference[(oldest + block - 1) % REFERENCE_HISTORY_FRAMES];
            int64_t previous_end = previous->end_time_us * 6;
            int64_t gap = block_start - previous_end;
            if (gap > 0 && gap <= REFERENCE_TIMESTAMP_JITTER_US * 6 &&
                previous_end < end_us * 6 && block_start > start)
            {
                /* 相邻 DMA 实际连续；仅补回调时间戳抖动造成的短空洞。
                 * 真正的长间隙仍保持缺失并交给上层告警。 */
                size_t first = previous_end <= start ? 0 :
                    (size_t)((previous_end - start + mic_period - 1) / mic_period);
                size_t last = (size_t)((block_start - start + mic_period - 1) / mic_period);
                if (last > count)
                {
                    last = count;
                }
                int64_t span = speaker_period + gap;
                for (size_t i = first; i < last; ++i)
                {
                    if (covered[i])
                    {
                        continue;
                    }
                    int64_t position = start + (int64_t)i * mic_period;
                    int64_t fraction = position - (previous_end - speaker_period);
                    int32_t before = previous->samples[REFERENCE_FRAME_SAMPLES - 1];
                    int32_t after = frame->samples[0];
                    samples[i] = (int16_t)((before * (span - fraction) + after * fraction) / span);
                    covered[i] = true;
                    ++matched;
                }
            }
        }
        if (block_end <= start || block_start >= end_us * 6)
        {
            continue;
        }
        size_t first = block_start <= start ? 0 : (size_t)((block_start - start + mic_period - 1) / mic_period);
        size_t last = (size_t)((block_end - start + mic_period - 1) / mic_period);
        if (last > count)
        {
            last = count;
        }
        for (size_t i = first; i < last; ++i)
        {
            int64_t position = start + (int64_t)i * mic_period - block_start;
            size_t source = (size_t)(position / speaker_period);
            if (source < REFERENCE_FRAME_SAMPLES)
            {
                /* 24 kHz DMA 参考按采样时刻线性插值为 16 kHz，供 AFE 使用。 */
                int64_t fraction = position % speaker_period;
                int32_t first_sample = frame->samples[source];
                int32_t next_sample = source + 1 < REFERENCE_FRAME_SAMPLES ?
                    frame->samples[source + 1] : first_sample;
                samples[i] = (int16_t)((first_sample * (speaker_period - fraction) +
                                        next_sample * fraction) / speaker_period);
                if (!covered[i])
                {
                    covered[i] = true;
                    ++matched;
                }
            }
        }
    }
    portEXIT_CRITICAL(&s_reference_lock);
    return matched;
}

/**
 * @brief 初始化 I2S1 播放通道并默认关闭功放。重复调用返回 DESK_COMPANION_STATUS_INVALID_STATE。
 */
desk_companion_status_t ns4168_init(void)
{
    if (s_tx != NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    /* 先确保功放断电，再配置 I2S，避免初始化瞬间发出噪声。 */
    if (pca9557_board_set(PCA9557_PA_CTRL, false) != DESK_COMPANION_STATUS_OK)
    {
        return DESK_COMPANION_STATUS_IO;
    }

    s_reference = heap_caps_calloc(REFERENCE_HISTORY_FRAMES, sizeof(playback_reference_t),
                                   MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    s_reference_ready = xSemaphoreCreateBinary();
    if (s_reference == NULL || s_reference_ready == NULL)
    {
        ns4168_deinit();
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    s_reference_head = s_reference_count = 0;
    s_muted = true;

    const core_i2s_config_t config = {
        .port = BOARD_I2S_PORT_NUM,
        .clock_pin = BOARD_I2S_BCLK_GPIO,
        .word_select_pin = BOARD_I2S_WS_GPIO,
        .data_pin = BOARD_I2S_DOUT_GPIO,
        .sample_rate = SPEAKER_SAMPLE_RATE_HZ,
        .channels = 1,
        .dma_frame_samples = REFERENCE_FRAME_SAMPLES,
        .dma_buffer_count = 6,
        .dma_callback = speaker_dma_complete,
    };
    desk_companion_status_t status = core_i2s_tx_create(&config, &s_tx);
    if (status != DESK_COMPANION_STATUS_OK)
    {
        ESP_LOGE(TAG, "I2S TX init failed: status=%d", (int)status);
        ns4168_deinit();
        return status;
    }
    s_mutex = xSemaphoreCreateMutex();
    if (s_mutex == NULL)
    {
        /* 互斥锁创建失败必须销毁已创建的通道，否则下次 init 会被 INVALID_STATE 挡住。 */
        ns4168_deinit();
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    ESP_LOGI(TAG, "NS4168 I2S1 ready: BCLK=GPIO%d LRCLK=GPIO%d DATA=GPIO%d",
             BOARD_I2S_BCLK_GPIO, BOARD_I2S_WS_GPIO, BOARD_I2S_DOUT_GPIO);
    ESP_LOGI(TAG, "Speaker DMA: 6 x 360 samples, 90 ms at 24 kHz");
    return DESK_COMPANION_STATUS_OK;
}

/**
 * @brief 启用 I2S 通道并打开功放；已打开时直接返回 OK（幂等）。
 */
desk_companion_status_t ns4168_open(void)
{
    if (s_tx == NULL || s_mutex == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    if (s_open)
    {
        return DESK_COMPANION_STATUS_OK;
    }
    desk_companion_status_t status = core_i2s_enable(s_tx);
    if (status != DESK_COMPANION_STATUS_OK)
    {
        return status;
    }
    status = pca9557_board_set(PCA9557_PA_CTRL, true);
    if (status != DESK_COMPANION_STATUS_OK)
    {
        // 功放控制失败时回滚通道，避免下一次 open() 因已启用而失败。
        (void)core_i2s_disable(s_tx);
        return status;
    }
    s_open = true;
    portENTER_CRITICAL(&s_reference_lock);
    s_muted = false;
    portEXIT_CRITICAL(&s_reference_lock);
    return DESK_COMPANION_STATUS_OK;
}

/**
 * @brief 阻塞写入音频数据；需先调用 ns4168_open()。
 *
 * @param data 16 bit 单声道 PCM（24 kHz）字节流，最多等待 1000 ms。
 * @return 全部写完返回 DESK_COMPANION_STATUS_OK；短写或通道错误返回 DESK_COMPANION_STATUS_IO。
 */
desk_companion_status_t ns4168_write(const uint8_t *data, size_t length)
{
    if (!s_open || data == NULL || length == 0)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    /* 独占 I2S 通道：多个调用方串行化写入。 */
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE)
    {
        return DESK_COMPANION_STATUS_TIMEOUT;
    }
    size_t written = 0;
    desk_companion_status_t status = core_i2s_write(s_tx, data, length, &written, 1000);
    xSemaphoreGive(s_mutex);
    return status != DESK_COMPANION_STATUS_OK ? status :
           written == length ? DESK_COMPANION_STATUS_OK : DESK_COMPANION_STATUS_IO;
}

/**
 * @brief 设置静音；仅在通道已打开时生效（未打开时忽略）。
 *
 * 暂停播放用静音实现，避免销毁/重建 I2S 通道带来的爆音与延迟。
 */
void ns4168_set_mute(bool muted)
{
    if (s_open)
    {
        if (pca9557_board_set(PCA9557_PA_CTRL, !muted) == DESK_COMPANION_STATUS_OK)
        {
            portENTER_CRITICAL(&s_reference_lock);
            s_muted = muted;
            portEXIT_CRITICAL(&s_reference_lock);
        }
    }
}

desk_companion_status_t ns4168_cancel(void)
{
    if (!s_open || s_mutex == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    desk_companion_status_t status = pca9557_board_set(PCA9557_PA_CTRL, false);
    if (status == DESK_COMPANION_STATUS_OK)
    {
        portENTER_CRITICAL(&s_reference_lock);
        s_muted = true;
        portEXIT_CRITICAL(&s_reference_lock);
    }
    desk_companion_status_t cancel_status = core_i2s_cancel_tx(s_tx);
    xSemaphoreGive(s_mutex);
    return status != DESK_COMPANION_STATUS_OK ? status : cancel_status;
}

/**
 * @brief 关闭功放并销毁 I2S 通道与互斥锁。
 */
void ns4168_deinit(void)
{
    (void)pca9557_board_set(PCA9557_PA_CTRL, false);
    if (s_tx != NULL)
    {
        core_i2s_destroy(s_tx);
        s_tx = NULL;
    }
    if (s_mutex != NULL)
    {
        vSemaphoreDelete(s_mutex);
        s_mutex = NULL;
    }
    s_open = false;
    if (s_reference_ready != NULL)
    {
        vSemaphoreDelete(s_reference_ready);
        s_reference_ready = NULL;
    }
    free(s_reference);
    s_reference = NULL;
    s_reference_count = 0;
}
