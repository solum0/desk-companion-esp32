/*
 * LMD2718 PDM 麦克风：I2S0 的 PDM RX 模式，输出 16 kHz/16 bit 单声道 PCM。
 * 与 NS4168 播放（I2S1）分属不同端口，两者可并行工作。
 */
#include "Desk_Companion_lmd2718.h"

#include "Desk_Companion_board_pins.h"
#include "Desk_Companion_core_i2s.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "esp_heap_caps.h"
#include <string.h>

#define TAG "lmd2718"

static core_i2s_handle_t s_rx;
/* 读互斥锁：常驻监测任务、WebSocket 传音任务与诊断任务会争抢同一路 I2S0。 */
static SemaphoreHandle_t s_read_mutex;
static QueueHandle_t s_frames;
static StaticQueue_t s_frame_control;
static uint8_t *s_frame_storage;
static uint32_t s_sequence;

static bool microphone_dma_complete(const int16_t *samples, size_t count,
                                    int64_t end_time_us, void *context)
{
    (void)context;
    if (count != LMD2718_FRAME_SAMPLES)
    {
        return false;
    }
    lmd2718_frame_t frame = {.end_time_us = end_time_us, .sequence = ++s_sequence};
    memcpy(frame.samples, samples, sizeof(frame.samples));
    BaseType_t wake = pdFALSE;
    if (xQueueIsQueueFullFromISR(s_frames))
    {
        lmd2718_frame_t discarded;
        xQueueReceiveFromISR(s_frames, &discarded, &wake);
    }
    xQueueSendFromISR(s_frames, &frame, &wake);
    return wake == pdTRUE;
}

/**
 * @brief 初始化并启用 I2S0 的 PDM 接收通道。重复调用返回 DESK_COMPANION_STATUS_INVALID_STATE。
 */
desk_companion_status_t lmd2718_init(void)
{
    if (s_rx != NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }

    /* ISR 使用的队列存储必须放在内部 RAM，不能由普通 malloc 自动落到 PSRAM。 */
    s_frame_storage = heap_caps_calloc(12, sizeof(lmd2718_frame_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (s_frame_storage == NULL)
    {
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    s_frames = xQueueCreateStatic(12, sizeof(lmd2718_frame_t), s_frame_storage, &s_frame_control);
    s_sequence = 0;

    // ESP32-S3 的 PDM 转 PCM 仅由 I2S0 提供；NS4168 播放使用 I2S1。
    const core_i2s_config_t config = {
        .port = BOARD_MIC_I2S_PORT_NUM,
        .clock_pin = BOARD_MIC_CLK_GPIO,
        .word_select_pin = -1,
        .data_pin = BOARD_MIC_DATA_GPIO,
        .sample_rate = 16000,
        .dma_frame_samples = LMD2718_FRAME_SAMPLES,
        .dma_callback = microphone_dma_complete,
    };
    desk_companion_status_t status = core_i2s_pdm_rx_create(&config, &s_rx);
    if (status == DESK_COMPANION_STATUS_OK)
    {
        status = core_i2s_enable(s_rx);
    }
    if (status != DESK_COMPANION_STATUS_OK)
    {
        ESP_LOGE(TAG, "PDM RX init failed: status=%d", (int)status);
        lmd2718_deinit();
        return status;
    }
    s_read_mutex = xSemaphoreCreateMutex();
    if (s_read_mutex == NULL)
    {
        lmd2718_deinit();
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    ESP_LOGI(TAG, "LMD2718 PDM ready: CLK=GPIO%d DATA=GPIO%d",
             BOARD_MIC_CLK_GPIO, BOARD_MIC_DATA_GPIO);
    return DESK_COMPANION_STATUS_OK;
}

/**
 * @brief 读取一帧 16 kHz 单声道 PCM（最多 1000 ms 等待）。
 *
 * @param bytes_read 实际读到的字节数，调用方需按此长度处理。
 * @return 取得互斥锁超时返回 DESK_COMPANION_STATUS_TIMEOUT；读失败返回底层状态码。
 */
desk_companion_status_t lmd2718_read(uint8_t *data, size_t length, size_t *bytes_read)
{
    if (s_rx == NULL || s_read_mutex == NULL || data == NULL || bytes_read == NULL || length == 0)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    *bytes_read = 0;
    /* 锁等待 1 秒：多个读取方共存时，让出者能及时得到采样而不必长时间阻塞。 */
    if (xSemaphoreTake(s_read_mutex, pdMS_TO_TICKS(1000)) != pdTRUE)
    {
        return DESK_COMPANION_STATUS_TIMEOUT;
    }
    desk_companion_status_t status = core_i2s_read(s_rx, data, length, bytes_read, 1000);
    xSemaphoreGive(s_read_mutex);
    return status;
}

/**
 * @brief 销毁 PDM 接收通道与读互斥锁。
 */
void lmd2718_deinit(void)
{
    if (s_rx != NULL)
    {
        core_i2s_destroy(s_rx);
        s_rx = NULL;
    }
    if (s_read_mutex != NULL)
    {
        vSemaphoreDelete(s_read_mutex);
        s_read_mutex = NULL;
    }
    if (s_frames != NULL)
    {
        vQueueDelete(s_frames);
        s_frames = NULL;
    }
    free(s_frame_storage);
    s_frame_storage = NULL;
}

desk_companion_status_t lmd2718_read_frame(lmd2718_frame_t *frame, uint32_t timeout_ms)
{
    if (s_frames == NULL || frame == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    return xQueueReceive(s_frames, frame, pdMS_TO_TICKS(timeout_ms)) == pdTRUE ?
           DESK_COMPANION_STATUS_OK : DESK_COMPANION_STATUS_TIMEOUT;
}
