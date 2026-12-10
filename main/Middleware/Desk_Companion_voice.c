/* Middleware：BSP 音频采集/播放、Opus 和本地唤醒；不依赖网络或 App。 */
#include <stdbool.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "Desk_Companion_voice.h"
#include "Desk_Companion_lmd2718.h"
#include "Desk_Companion_ns4168.h"
#include "Desk_Companion_afe.h"
#include "Desk_Companion_voice_memory.h"
#include "esp_opus_enc.h"
#include "esp_opus_dec.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#define VOICE_PCM_SAMPLES 960 /* 16 kHz，60 ms，16 bit 单声道。 */
#define VOICE_PLAYBACK_SAMPLE_RATE 24000
#define VOICE_OUTPUT_BLOCK_SAMPLES (VOICE_PLAYBACK_SAMPLE_RATE / 100) /* 每次写入 10 ms。 */
#define VOICE_PACKET_SIZE 4096
#define VOICE_QUEUE_LENGTH 48
#define VOICE_DECODE_SAMPLES (VOICE_PLAYBACK_SAMPLE_RATE * 120 / 1000)
#define VOICE_PREBUFFER_TARGET_SAMPLES (CONFIG_DESK_COMPANION_PLAYBACK_PREBUFFER_MS * VOICE_PLAYBACK_SAMPLE_RATE / 1000)
/* 最后一帧可能跨过目标时长，额外预留一个最大 Opus 帧。 */
#define VOICE_PREBUFFER_CAPACITY (VOICE_PREBUFFER_TARGET_SAMPLES + VOICE_DECODE_SAMPLES)
#define VOICE_CAPTURE_DONE BIT0
#define VOICE_PLAY_DONE BIT1
#define VOICE_PROCESS_DONE BIT2
#define VOICE_UPLOAD_DONE BIT3
#define VOICE_DECODE_DONE BIT4
#define VOICE_PLAYBACK_QUEUE_LENGTH 2 /* 沿用小智的独立 PCM 播放队列。 */
#define VOICE_UPLOAD_QUEUE_LENGTH 8
#define VOICE_CAPTURE_STACK_SIZE 24576
#define VOICE_PLAY_STACK_SIZE 8192
#define VOICE_DECODE_STACK_SIZE 16384
#define VOICE_PROCESS_STACK_SIZE 24576
#define VOICE_UPLOAD_STACK_SIZE 8192
#define VOICE_VOLUME_GAIN_MAX 32000
#define VOICE_VOLUME_GAIN_STEP 67 /* 24 kHz 下全量程变化约 20 ms。 */

typedef struct
{
    uint32_t generation;
    uint16_t length; /* 0 表示当前回答结束，必须排在最后一个音频包之后。 */
    bool raw_pcm;
    uint8_t data[VOICE_PACKET_SIZE];
} voice_packet_t;

typedef struct
{
    uint32_t generation;
    uint16_t sample_count; /* 0 为回答结束，不能越过此前的 PCM。 */
    int16_t samples[VOICE_DECODE_SAMPLES];
} voice_playback_packet_t;

typedef struct
{
    uint32_t generation;
    size_t buffered_samples;
    TickType_t first_frame_tick;
    bool started;
} voice_prebuffer_t;

static const char *TAG = "desk_voice";
static atomic_int s_mode;
static atomic_bool s_stopping;
static atomic_uint s_generation;
static atomic_uint s_wake_ignore_until;
static atomic_bool s_accepting_playback;
static atomic_uint s_volume_percent = 50;
/* 仅播放任务更新实际增益，UI 只修改原子目标值。 */
static int32_t s_volume_gain = VOICE_VOLUME_GAIN_MAX / 2;
static void *s_encoder;
static void *s_decoder;
static size_t s_feed_chunk;
static int16_t *s_afe_input;
static int16_t *s_pcm;
static uint8_t *s_encoded;
static int s_encoded_size;
static int16_t *s_decoded;
static int16_t *s_prebuffer;
static voice_packet_t *s_received;
static voice_packet_t *s_enqueue;
static uint8_t *s_queue_storage;
static StaticQueue_t s_queue_control;
static QueueHandle_t s_queue;
static QueueHandle_t s_playback_queue;
static StaticQueue_t s_playback_control;
static uint8_t *s_playback_storage;
static voice_playback_packet_t *s_playback_enqueue;
static voice_playback_packet_t *s_playback_received;
static QueueHandle_t s_upload_queue;
static StaticQueue_t s_upload_control;
static uint8_t *s_upload_storage;
static voice_packet_t *s_upload_enqueue;
static voice_packet_t *s_upload_received;
static atomic_uint s_upload_generation;
static atomic_uint s_mic_level;
static atomic_uint s_reference_level;
static SemaphoreHandle_t s_enqueue_mutex;
static SemaphoreHandle_t s_play_mutex;
static SemaphoreHandle_t s_playback_mutex;
static atomic_bool s_output_active;
static EventGroupHandle_t s_done;
static void *s_capture_task;
static void *s_process_task;
static void *s_play_task;
static void *s_decode_task;
static void *s_upload_task;
static desk_voice_encoded_callback_t s_encoded_callback;
static desk_voice_event_callback_t s_event_callback;

static void voice_notify(desk_voice_event_t event)
{
    if (s_event_callback != NULL && !atomic_load(&s_stopping))
    {
        s_event_callback(event, atomic_load(&s_generation));
    }
}

void desk_companion_voice_set_volume(uint8_t percent)
{
    unsigned volume = percent > 100 ? 100 : percent;
    atomic_store(&s_volume_percent, volume);
    ESP_LOGI(TAG, "Speaker volume: %u%%", volume);
}

uint8_t desk_companion_voice_get_volume(void)
{
    return (uint8_t)atomic_load(&s_volume_percent);
}

void desk_companion_voice_set_mode(desk_voice_mode_t mode)
{
    int previous = atomic_exchange(&s_mode, mode);
    if (previous != mode)
    {
        /* 一次聆听结束后，尚未发送的编码帧不能进入后续聆听。 */
        atomic_fetch_add(&s_upload_generation, 1);
    }
    if (mode == DESK_VOICE_WAKE_STANDBY && previous != mode)
    {
        /* 取消播放后的剩余 DMA 音频不能触发本地自唤醒。 */
        atomic_store(&s_wake_ignore_until, xTaskGetTickCount() + pdMS_TO_TICKS(300));
    }
}

void desk_companion_voice_flush(void)
{
    if (s_enqueue_mutex != NULL)
    {
        xSemaphoreTake(s_enqueue_mutex, portMAX_DELAY);
    }
    atomic_store(&s_accepting_playback, false);
    atomic_fetch_add(&s_generation, 1);
    if (s_queue != NULL)
    {
        xQueueReset(s_queue);
    }
    if (s_enqueue_mutex != NULL)
    {
        xSemaphoreGive(s_enqueue_mutex);
    }
    if (s_playback_mutex != NULL && s_playback_queue != NULL)
    {
        /* PCM 队列发送不在锁内阻塞；代次检查与入队一起串行化，防止取消后迟到入队。 */
        xSemaphoreTake(s_playback_mutex, portMAX_DELAY);
        xQueueReset(s_playback_queue);
        xSemaphoreGive(s_playback_mutex);
    }
    if (s_play_mutex != NULL)
    {
        /* 与每个 10 ms PCM 写入块串行化，禁止取消之后旧任务再次打开功放。 */
        xSemaphoreTake(s_play_mutex, portMAX_DELAY);
        desk_companion_status_t status = ns4168_cancel();
        atomic_store(&s_output_active, false);
        xSemaphoreGive(s_play_mutex);
        if (status != DESK_COMPANION_STATUS_OK)
        {
            voice_notify(DESK_VOICE_ERROR);
        }
    }
}

uint32_t desk_companion_voice_begin_playback(void)
{
    desk_companion_voice_flush();
    desk_companion_voice_set_mode(DESK_VOICE_SPEAKING);
    atomic_store(&s_accepting_playback, true);
    return atomic_load(&s_generation);
}

static desk_companion_status_t voice_enqueue(const uint8_t *data, size_t length, uint32_t generation, bool raw_pcm)
{
    if (s_queue == NULL || atomic_load(&s_stopping) || length > VOICE_PACKET_SIZE)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    if (xSemaphoreTake(s_enqueue_mutex, pdMS_TO_TICKS(100)) != pdTRUE)
    {
        return DESK_COMPANION_STATUS_TIMEOUT;
    }
    if (!atomic_load(&s_accepting_playback) || generation != atomic_load(&s_generation))
    {
        /* 唤醒已取消回答时，丢弃网络线程已经借用的迟到包和结束标记。 */
        xSemaphoreGive(s_enqueue_mutex);
        return DESK_COMPANION_STATUS_OK;
    }
    s_enqueue->generation = atomic_load(&s_generation);
    s_enqueue->length = (uint16_t)length;
    s_enqueue->raw_pcm = raw_pcm;
    if (length != 0)
    {
        memcpy(s_enqueue->data, data, length);
    }
    /* 回调返回前复制 SDK 借用缓冲区，网络线程不执行解码或阻塞 I2S 写。 */
    bool queued = xQueueSend(s_queue, s_enqueue, pdMS_TO_TICKS(100)) == pdTRUE;
    xSemaphoreGive(s_enqueue_mutex);
    if (!queued)
    {
        ESP_LOGE(TAG, "Playback queue full; aborting this answer");
        voice_notify(DESK_VOICE_ERROR);
    }
    return queued ? DESK_COMPANION_STATUS_OK : DESK_COMPANION_STATUS_TIMEOUT;
}

desk_companion_status_t desk_companion_voice_receive(const uint8_t *data, size_t length, uint32_t generation)
{
    if (data == NULL || length == 0)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    return voice_enqueue(data, length, generation, false);
}

desk_companion_status_t desk_companion_voice_receive_pcm(const int16_t *samples, size_t count, uint32_t generation)
{
    if (samples == NULL || count == 0 || count > VOICE_PACKET_SIZE / sizeof(int16_t))
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    return voice_enqueue((const uint8_t *)samples, count * sizeof(int16_t), generation, true);
}

desk_companion_status_t desk_companion_voice_finish_playback(uint32_t generation)
{
    return voice_enqueue(NULL, 0, generation, false);
}

static void voice_capture_task(void *argument)
{
    (void)argument;
    size_t used = 0;
    uint32_t previous_sequence = 0;
    int64_t previous_end_time_us = 0;
    unsigned missing_reference_frames = 0;
    lmd2718_frame_t frame;
    int16_t reference[LMD2718_FRAME_SAMPLES];
    while (!atomic_load(&s_stopping))
    {
        desk_companion_status_t status = lmd2718_read_frame(&frame, 100);
        if (status == DESK_COMPANION_STATUS_TIMEOUT)
        {
            continue;
        }
        if (status != DESK_COMPANION_STATUS_OK)
        {
            used = 0;
            ESP_LOGW(TAG, "Microphone read failed: status=%d", (int)status);
            voice_notify(DESK_VOICE_ERROR);
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if (previous_sequence != 0 && (frame.sequence != previous_sequence + 1 ||
            frame.end_time_us - previous_end_time_us > 15000))
        {
            used = 0;
            ESP_LOGW(TAG, "Microphone DMA gap: previous=%lu current=%lu",
                     (unsigned long)previous_sequence, (unsigned long)frame.sequence);
        }
        previous_sequence = frame.sequence;
        previous_end_time_us = frame.end_time_us;
        size_t matched = ns4168_read_reference(reference, LMD2718_FRAME_SAMPLES, frame.end_time_us,
                                                CONFIG_DESK_COMPANION_AEC_REFERENCE_DELAY_MS);
        /* 预缓冲期间功放静音，尚无播放回声；此时参考历史不足不算 AEC 故障。 */
        if (matched < LMD2718_FRAME_SAMPLES && atomic_load(&s_output_active) &&
            atomic_load(&s_mode) == DESK_VOICE_SPEAKING &&
            ++missing_reference_frames % 100 == 1)
        {
            ESP_LOGW(TAG, "AEC reference coverage: %u/160 samples (DMA timestamp alignment)", (unsigned)matched);
        }
        for (size_t i = 0; i < LMD2718_FRAME_SAMPLES; ++i)
        {
            /* 增益由 AFE 在回声处理后应用，避免先放大原始麦克风造成削顶。 */
            s_afe_input[2 * used] = frame.samples[i];
            s_afe_input[2 * used + 1] = reference[i];
            if (++used == s_feed_chunk)
            {
                status = desk_companion_afe_feed(s_afe_input);
                used = 0;
                if (status != DESK_COMPANION_STATUS_OK)
                {
                    voice_notify(DESK_VOICE_ERROR);
                }
            }
        }
        unsigned mic_level = 0;
        unsigned reference_level = 0;
        for (size_t i = 0; i < LMD2718_FRAME_SAMPLES; ++i)
        {
            mic_level += (unsigned)abs((int)frame.samples[i]);
            reference_level += (unsigned)abs((int)reference[i]);
        }
        atomic_store(&s_mic_level, mic_level / LMD2718_FRAME_SAMPLES);
        atomic_store(&s_reference_level, reference_level / LMD2718_FRAME_SAMPLES);
    }
    xEventGroupSetBits(s_done, VOICE_CAPTURE_DONE);
    for (;;)
    {
        vTaskSuspend(NULL);
    }
}

static bool voice_queue_upload(const uint8_t *data, size_t length, uint32_t generation)
{
    if (length > VOICE_PACKET_SIZE || s_upload_queue == NULL)
    {
        return false;
    }
    /* 监控与 JPEG 共用网络通道，短时拥塞不能结束整个监控会话。
     * 只在监控模式丢弃最旧语音帧，普通对话仍保留原来的失败处理。 */
    if (atomic_load(&s_mode) == DESK_VOICE_MONITOR &&
        uxQueueMessagesWaiting(s_upload_queue) >= VOICE_UPLOAD_QUEUE_LENGTH)
    {
        (void)xQueueReceive(s_upload_queue, s_upload_enqueue, 0);
    }
    s_upload_enqueue->generation = generation;
    s_upload_enqueue->length = (uint16_t)length;
    memcpy(s_upload_enqueue->data, data, length);
    /* 网络等待只能发生在上传任务；AFE fetch 不能等待队列腾出空间。 */
    return xQueueSend(s_upload_queue, s_upload_enqueue, 0) == pdTRUE;
}

static bool voice_upload_current(uint32_t generation)
{
    int mode = atomic_load(&s_mode);
    return !atomic_load(&s_stopping) && (mode == DESK_VOICE_LISTENING || mode == DESK_VOICE_MONITOR) &&
           generation == atomic_load(&s_upload_generation);
}

static void voice_upload_task(void *argument)
{
    (void)argument;
    while (!atomic_load(&s_stopping))
    {
        if (xQueueReceive(s_upload_queue, s_upload_received, pdMS_TO_TICKS(100)) == pdTRUE &&
            voice_upload_current(s_upload_received->generation) && s_encoded_callback != NULL)
        {
            s_encoded_callback(s_upload_received->data, s_upload_received->length);
        }
    }
    xEventGroupSetBits(s_done, VOICE_UPLOAD_DONE);
    for (;;)
    {
        vTaskSuspend(NULL);
    }
}

static void voice_process_task(void *argument)
{
    (void)argument;
    size_t pcm_used = 0;
    int previous_mode = -1;
    bool wake_enabled = true;
    bool upload_failed = false;
    TickType_t level_deadline = 0;
    while (!atomic_load(&s_stopping))
    {
        int mode = atomic_load(&s_mode);
        uint32_t upload_generation = atomic_load(&s_upload_generation);
        if (mode != previous_mode)
        {
            pcm_used = 0;
            previous_mode = mode;
            upload_failed = false;
            ESP_LOGI(TAG, "Voice mode=%d; WakeNet requested=%s", mode,
                     mode == DESK_VOICE_WAKE_STANDBY || mode == DESK_VOICE_SPEAKING ? "on" : "off");
        }
        bool detect = mode == DESK_VOICE_WAKE_STANDBY || mode == DESK_VOICE_SPEAKING;
        if (wake_enabled != detect)
        {
            desk_companion_afe_set_wake_enabled(detect);
            wake_enabled = detect;
        }
        const int16_t *samples = NULL;
        size_t count = 0;
        bool wake = false;
        desk_companion_status_t status = desk_companion_afe_fetch(&samples, &count, &wake, 100);
        if (status == DESK_COMPANION_STATUS_TIMEOUT)
        {
            continue;
        }
        if (status != DESK_COMPANION_STATUS_OK)
        {
            voice_notify(DESK_VOICE_ERROR);
            continue;
        }
        /* fetch 可能跨越模式切换；过期块不能触发唤醒或上传。 */
        if (mode != atomic_load(&s_mode))
        {
            pcm_used = 0;
            continue;
        }
        if (mode == DESK_VOICE_SPEAKING && (int32_t)(xTaskGetTickCount() - level_deadline) >= 0)
        {
            unsigned level = 0;
            for (size_t i = 0; i < count; ++i)
            {
                level += (unsigned)abs((int)samples[i]);
            }
            /* 平均绝对幅度用于上板定位过度抑制/参考缺失，不是 AEC 抑制量测量。 */
            ESP_LOGI(TAG, "AEC amplitude: mic=%u ref=%u output=%u (mean absolute PCM)",
                     atomic_load(&s_mic_level), atomic_load(&s_reference_level), level / count);
            level_deadline = xTaskGetTickCount() + pdMS_TO_TICKS(2000);
        }
        if (detect && wake && (int32_t)(xTaskGetTickCount() - atomic_load(&s_wake_ignore_until)) >= 0)
        {
            int expected = mode;
            if (atomic_compare_exchange_strong(&s_mode, &expected, DESK_VOICE_PAUSED))
            {
                atomic_store(&s_wake_ignore_until, xTaskGetTickCount() + pdMS_TO_TICKS(1000));
                ESP_LOGI(TAG, "Wake word detected: 你好小智 (%s)",
                         mode == DESK_VOICE_SPEAKING ? "interrupt playback" : "standby");
                voice_notify(DESK_VOICE_WAKE_DETECTED);
            }
            continue;
        }
        if (mode != DESK_VOICE_LISTENING && mode != DESK_VOICE_MONITOR)
        {
            continue;
        }
        size_t offset = 0;
        while (offset < count && atomic_load(&s_mode) == mode)
        {
            size_t copy = count - offset;
            if (copy > VOICE_PCM_SAMPLES - pcm_used)
            {
                copy = VOICE_PCM_SAMPLES - pcm_used;
            }
            memcpy(s_pcm + pcm_used, samples + offset, copy * sizeof(int16_t));
            offset += copy;
            pcm_used += copy;
            if (pcm_used != VOICE_PCM_SAMPLES)
            {
                continue;
            }
            esp_audio_enc_in_frame_t input = {.buffer = (uint8_t *)s_pcm, .len = VOICE_PCM_SAMPLES * 2};
            esp_audio_enc_out_frame_t output = {.buffer = s_encoded, .len = s_encoded_size};
            esp_audio_err_t error = esp_opus_enc_process(s_encoder, &input, &output);
            pcm_used = 0;
            if (error != ESP_AUDIO_ERR_OK)
            {
                ESP_LOGE(TAG, "Opus encode failed: %d", error);
                voice_notify(DESK_VOICE_ERROR);
            }
            else if (voice_upload_current(upload_generation) && !upload_failed &&
                     !voice_queue_upload(s_encoded, output.encoded_bytes, upload_generation))
            {
                upload_failed = true;
                ESP_LOGW(TAG, "Voice upload queue full; ending listening without blocking AFE");
                voice_notify(DESK_VOICE_ERROR);
            }
        }
    }
    xEventGroupSetBits(s_done, VOICE_PROCESS_DONE);
    /* 控制任务收到 DONE 后删除 WithCaps 任务，避免自删还要临时分配清理任务。 */
    for (;;)
    {
        vTaskSuspend(NULL);
    }
}

static desk_companion_status_t voice_write_pcm(const int16_t *samples, size_t count, uint32_t generation)
{
    int16_t output[VOICE_OUTPUT_BLOCK_SAMPLES];
    for (size_t offset = 0; offset < count; offset += VOICE_OUTPUT_BLOCK_SAMPLES)
    {
        size_t block = count - offset;
        if (block > VOICE_OUTPUT_BLOCK_SAMPLES)
        {
            block = VOICE_OUTPUT_BLOCK_SAMPLES;
        }
        xSemaphoreTake(s_play_mutex, portMAX_DELAY);
        if (generation != atomic_load(&s_generation) || atomic_load(&s_stopping))
        {
            xSemaphoreGive(s_play_mutex);
            return DESK_COMPANION_STATUS_INVALID_STATE;
        }
        int32_t target_gain = (int32_t)atomic_load(&s_volume_percent) * (VOICE_VOLUME_GAIN_MAX / 100);
        if (!atomic_load(&s_output_active))
        {
            s_volume_gain = target_gain;
            ns4168_set_mute(false);
            atomic_store(&s_output_active, true);
        }
        /* 在实际写入前调音量，已经预缓冲的 PCM 也能立即响应按键。
         * 增益只衰减不放大，32 bit 乘积不会溢出；DMA 回声参考自然跟随输出。 */
        for (size_t i = 0; i < block; ++i)
        {
            if (s_volume_gain < target_gain)
            {
                s_volume_gain += VOICE_VOLUME_GAIN_STEP;
                if (s_volume_gain > target_gain)
                {
                    s_volume_gain = target_gain;
                }
            }
            else if (s_volume_gain > target_gain)
            {
                s_volume_gain -= VOICE_VOLUME_GAIN_STEP;
                if (s_volume_gain < target_gain)
                {
                    s_volume_gain = target_gain;
                }
            }
            output[i] = (int16_t)((int32_t)samples[offset + i] * s_volume_gain / VOICE_VOLUME_GAIN_MAX);
        }
        desk_companion_status_t status = ns4168_write((const uint8_t *)output, block * sizeof(output[0]));
        xSemaphoreGive(s_play_mutex);
        if (status != DESK_COMPANION_STATUS_OK)
        {
            return status;
        }
    }
    return DESK_COMPANION_STATUS_OK;
}

static void voice_prebuffer_reset(voice_prebuffer_t *buffer, uint32_t generation)
{
    buffer->generation = generation;
    buffer->buffered_samples = 0;
    buffer->first_frame_tick = 0;
    buffer->started = false;
}

static desk_companion_status_t voice_prebuffer_start(voice_prebuffer_t *buffer, const char *reason)
{
    if (buffer->buffered_samples == 0)
    {
        return DESK_COMPANION_STATUS_OK;
    }
    size_t count = buffer->buffered_samples;
    buffer->buffered_samples = 0;
    buffer->started = true;
    /* 沿用每 10 ms 的代次检查，取消后的预缓冲不能再次打开功放。 */
    desk_companion_status_t status = voice_write_pcm(s_prebuffer, count, buffer->generation);
    if (status == DESK_COMPANION_STATUS_OK)
    {
        ESP_LOGI(TAG, "Playback prebuffer: %u ms (%s)",
                 (unsigned)(count * 1000 / VOICE_PLAYBACK_SAMPLE_RATE), reason);
    }
    return status;
}

static desk_companion_status_t voice_prebuffer_write(voice_prebuffer_t *buffer,
                                                    const int16_t *samples, size_t count)
{
    if (count == 0)
    {
        return DESK_COMPANION_STATUS_OK;
    }
    if (buffer->started || VOICE_PREBUFFER_TARGET_SAMPLES == 0)
    {
        buffer->started = true;
        return voice_write_pcm(samples, count, buffer->generation);
    }
    if (count > VOICE_PREBUFFER_CAPACITY - buffer->buffered_samples)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    if (buffer->buffered_samples == 0)
    {
        buffer->first_frame_tick = xTaskGetTickCount();
    }
    memcpy(s_prebuffer + buffer->buffered_samples, samples, count * sizeof(*samples));
    buffer->buffered_samples += count;
    if (buffer->buffered_samples >= VOICE_PREBUFFER_TARGET_SAMPLES)
    {
        return voice_prebuffer_start(buffer, "target");
    }
    return DESK_COMPANION_STATUS_OK;
}

static desk_companion_status_t voice_queue_pcm(const int16_t *samples, size_t count, uint32_t generation)
{
    if (s_playback_queue == NULL || count > VOICE_DECODE_SAMPLES || (samples == NULL && count != 0))
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    s_playback_enqueue->generation = generation;
    s_playback_enqueue->sample_count = (uint16_t)count;
    if (count != 0)
    {
        memcpy(s_playback_enqueue->samples, samples, count * sizeof(*samples));
    }
    for (;;)
    {
        xSemaphoreTake(s_playback_mutex, portMAX_DELAY);
        if (generation != atomic_load(&s_generation) || atomic_load(&s_stopping))
        {
            xSemaphoreGive(s_playback_mutex);
            return DESK_COMPANION_STATUS_INVALID_STATE;
        }
        bool queued = xQueueSend(s_playback_queue, s_playback_enqueue, 0) == pdTRUE;
        xSemaphoreGive(s_playback_mutex);
        if (queued)
        {
            return DESK_COMPANION_STATUS_OK;
        }
        /* 有界 PCM 队列对解码施加背压，不丢音频；取消/停止最多等一个短等待周期。 */
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static void voice_decode_task(void *argument)
{
    (void)argument;
    uint32_t decoder_generation = UINT32_MAX;
    while (!atomic_load(&s_stopping))
    {
        if (xQueueReceive(s_queue, s_received, pdMS_TO_TICKS(100)) != pdTRUE)
        {
            continue;
        }
        uint32_t generation = s_received->generation;
        if (generation != atomic_load(&s_generation) || atomic_load(&s_stopping))
        {
            continue;
        }
        desk_companion_status_t status;
        if (s_received->length == 0)
        {
            /* 结束标记经过同一 FIFO，播放完成由输出任务在尾音排空后通知。 */
            status = voice_queue_pcm(NULL, 0, generation);
        }
        else if (s_received->raw_pcm)
        {
            /* 本地铃声经过同一输出 FIFO、音量、AEC 参考和取消代次。 */
            memcpy(s_decoded, s_received->data, s_received->length);
            status = voice_queue_pcm(s_decoded, s_received->length / sizeof(int16_t), generation);
        }
        else
        {
            if (decoder_generation != generation)
            {
                esp_opus_dec_reset(s_decoder);
                decoder_generation = generation;
            }
            esp_audio_dec_in_raw_t raw = {.buffer = s_received->data, .len = s_received->length};
            esp_audio_dec_out_frame_t frame = {.buffer = (uint8_t *)s_decoded, .len = VOICE_DECODE_SAMPLES * 2};
            esp_audio_dec_info_t info = {0};
            TickType_t decode_started = xTaskGetTickCount();
            esp_audio_err_t error = esp_opus_dec_decode(s_decoder, &raw, &frame, &info);
            TickType_t decode_ticks = xTaskGetTickCount() - decode_started;
            if (decode_ticks > pdMS_TO_TICKS(60))
            {
                ESP_LOGW(TAG, "Opus decode elapsed: %u ms (includes scheduling)",
                         (unsigned)(decode_ticks * portTICK_PERIOD_MS));
            }
            if (error != ESP_AUDIO_ERR_OK || raw.consumed != s_received->length ||
                frame.decoded_size > VOICE_DECODE_SAMPLES * 2 || frame.decoded_size % sizeof(int16_t) != 0 ||
                info.channel != 1 || info.sample_rate != VOICE_PLAYBACK_SAMPLE_RATE)
            {
                ESP_LOGE(TAG, "Opus decode failed/unsupported: error=%d rate=%lu channels=%u", error,
                         (unsigned long)info.sample_rate, info.channel);
                if (generation == atomic_load(&s_generation))
                {
                    voice_notify(DESK_VOICE_ERROR);
                }
                continue;
            }
            if (frame.decoded_size == 0)
            {
                continue;
            }
            /* 解码 PCM 保持原幅度；音量和实际 DMA 参考由输出路径处理。 */
            status = voice_queue_pcm(s_decoded, frame.decoded_size / sizeof(*s_decoded), generation);
        }
        if (status != DESK_COMPANION_STATUS_OK && generation == atomic_load(&s_generation) &&
            !atomic_load(&s_stopping))
        {
            voice_notify(DESK_VOICE_ERROR);
        }
    }
    xEventGroupSetBits(s_done, VOICE_DECODE_DONE);
    for (;;)
    {
        vTaskSuspend(NULL);
    }
}

static void voice_play_task(void *argument)
{
    (void)argument;
    unsigned pcm_backlog_timeouts = 0;
    voice_prebuffer_t prebuffer = {.generation = UINT32_MAX};
    while (!atomic_load(&s_stopping))
    {
        uint32_t current_generation = atomic_load(&s_generation);
        if (prebuffer.generation != current_generation)
        {
            voice_prebuffer_reset(&prebuffer, current_generation);
            pcm_backlog_timeouts = 0;
        }
        TickType_t wait = pdMS_TO_TICKS(100);
        if (prebuffer.buffered_samples != 0)
        {
            /* 从首帧计时，持续到包也不能无限延后超时；tick 回绕用无符号差值。 */
            TickType_t elapsed = xTaskGetTickCount() - prebuffer.first_frame_tick;
            TickType_t limit = pdMS_TO_TICKS(CONFIG_DESK_COMPANION_PLAYBACK_PREBUFFER_TIMEOUT_MS);
            if (elapsed >= limit)
            {
                desk_companion_status_t status = voice_prebuffer_start(&prebuffer, "timeout");
                if (status != DESK_COMPANION_STATUS_OK &&
                    current_generation == atomic_load(&s_generation) && !atomic_load(&s_stopping))
                {
                    ESP_LOGE(TAG, "Speaker prebuffer write failed");
                    voice_notify(DESK_VOICE_ERROR);
                }
                continue;
            }
            if (wait > limit - elapsed)
            {
                wait = limit - elapsed;
            }
        }
        if (xQueueReceive(s_playback_queue, s_playback_received, wait) != pdTRUE)
        {
            UBaseType_t encoded_pending = uxQueueMessagesWaiting(s_queue);
            if (prebuffer.started && current_generation == atomic_load(&s_generation) &&
                atomic_load(&s_accepting_playback) && !atomic_load(&s_stopping) &&
                encoded_pending != 0)
            {
                /* 上游没有编码包时，句间和尾包等待属于正常空队列；只诊断已积压的解码工作。 */
                if (++pcm_backlog_timeouts >= 3 && (pcm_backlog_timeouts - 3) % 20 == 0)
                {
                    ESP_LOGW(TAG, "Playback PCM stalled with %u encoded packets pending",
                             (unsigned)encoded_pending);
                }
            }
            else
            {
                pcm_backlog_timeouts = 0;
            }
            continue;
        }
        pcm_backlog_timeouts = 0;
        uint32_t generation = s_playback_received->generation;
        if (generation != atomic_load(&s_generation))
        {
            continue;
        }
        /* 阻塞取包期间也可能开始新回答，不能沿用取包前的预缓冲代次。 */
        if (prebuffer.generation != generation)
        {
            voice_prebuffer_reset(&prebuffer, generation);
        }
        if (s_playback_received->sample_count == 0)
        {
            /* 短回答不必攒满目标时长；先输出缓存，再排空 DMA。空回答不打开功放。 */
            desk_companion_status_t status = voice_prebuffer_start(&prebuffer, "end");
            /* 写入 120 ms 静音，排空已交给 I2S DMA 的回答尾音后再恢复采集。 */
            if (status == DESK_COMPANION_STATUS_OK && prebuffer.started)
            {
                memset(s_playback_received->samples, 0, sizeof(s_playback_received->samples));
                status = voice_write_pcm(s_playback_received->samples, VOICE_DECODE_SAMPLES, generation);
            }
            xSemaphoreTake(s_play_mutex, portMAX_DELAY);
            if (generation == atomic_load(&s_generation))
            {
                ns4168_set_mute(true);
                atomic_store(&s_output_active, false);
                atomic_store(&s_accepting_playback, false);
            }
            xSemaphoreGive(s_play_mutex);
            if (generation == atomic_load(&s_generation))
            {
                if (s_event_callback != NULL && !atomic_load(&s_stopping))
                {
                    s_event_callback(status == DESK_COMPANION_STATUS_OK ?
                                     DESK_VOICE_PLAYBACK_DRAINED : DESK_VOICE_ERROR, generation);
                }
            }
            continue;
        }
        size_t sample_count = s_playback_received->sample_count;
        if (sample_count > VOICE_DECODE_SAMPLES)
        {
            voice_notify(DESK_VOICE_ERROR);
            continue;
        }
        if (voice_prebuffer_write(&prebuffer, s_playback_received->samples, sample_count) != DESK_COMPANION_STATUS_OK &&
            generation == atomic_load(&s_generation) && !atomic_load(&s_stopping))
        {
            ESP_LOGE(TAG, "Speaker write failed");
            voice_notify(DESK_VOICE_ERROR);
        }
    }
    ns4168_set_mute(true);
    xEventGroupSetBits(s_done, VOICE_PLAY_DONE);
    for (;;)
    {
        vTaskSuspend(NULL);
    }
}

desk_companion_status_t desk_companion_voice_stop(void)
{
    atomic_store(&s_stopping, true);
    atomic_store(&s_mode, DESK_VOICE_PAUSED);
    EventBits_t wanted = (s_capture_task != NULL ? VOICE_CAPTURE_DONE : 0) |
                        (s_play_task != NULL ? VOICE_PLAY_DONE : 0) |
                        (s_decode_task != NULL ? VOICE_DECODE_DONE : 0) |
                        (s_process_task != NULL ? VOICE_PROCESS_DONE : 0) |
                        (s_upload_task != NULL ? VOICE_UPLOAD_DONE : 0);
    if (wanted != 0 && (xEventGroupWaitBits(s_done, wanted, pdFALSE, pdTRUE,
                                           pdMS_TO_TICKS(15000)) & wanted) != wanted)
    {
        return DESK_COMPANION_STATUS_TIMEOUT;
    }
    desk_companion_voice_task_delete(s_capture_task);
    s_capture_task = NULL;
    desk_companion_voice_task_delete(s_process_task);
    s_process_task = NULL;
    desk_companion_voice_task_delete(s_play_task);
    s_play_task = NULL;
    desk_companion_voice_task_delete(s_decode_task);
    s_decode_task = NULL;
    desk_companion_voice_task_delete(s_upload_task);
    s_upload_task = NULL;
    if (s_encoder != NULL) esp_opus_enc_close(s_encoder);
    if (s_decoder != NULL) esp_opus_dec_close(s_decoder);
    s_encoder = s_decoder = NULL;
    if (s_queue != NULL) vQueueDelete(s_queue);
    s_queue = NULL;
    if (s_playback_queue != NULL) vQueueDelete(s_playback_queue);
    s_playback_queue = NULL;
    if (s_upload_queue != NULL) vQueueDelete(s_upload_queue);
    s_upload_queue = NULL;
    if (s_enqueue_mutex != NULL) vSemaphoreDelete(s_enqueue_mutex);
    s_enqueue_mutex = NULL;
    if (s_playback_mutex != NULL) vSemaphoreDelete(s_playback_mutex);
    s_playback_mutex = NULL;
    if (s_play_mutex != NULL)
    {
        vSemaphoreDelete(s_play_mutex);
    }
    s_play_mutex = NULL;
    if (s_done != NULL) vEventGroupDelete(s_done);
    s_done = NULL;
    free(s_afe_input); free(s_pcm); free(s_encoded); free(s_decoded); free(s_prebuffer);
    free(s_received); free(s_enqueue); free(s_queue_storage);
    free(s_playback_storage); free(s_playback_enqueue); free(s_playback_received);
    s_playback_storage = NULL;
    s_playback_enqueue = s_playback_received = NULL;
    free(s_upload_storage); free(s_upload_enqueue); free(s_upload_received);
    s_upload_storage = NULL;
    s_upload_enqueue = s_upload_received = NULL;
    s_afe_input = s_pcm = s_decoded = NULL;
    s_prebuffer = NULL;
    s_encoded = s_queue_storage = NULL;
    s_received = s_enqueue = NULL;
    desk_companion_afe_deinit();
    lmd2718_deinit();
    ns4168_deinit();
    s_encoded_callback = NULL;
    s_event_callback = NULL;
    return DESK_COMPANION_STATUS_OK;
}

desk_companion_status_t desk_companion_voice_start(desk_voice_encoded_callback_t encoded,
                                                   desk_voice_event_callback_t event)
{
    if (s_done != NULL || encoded == NULL || event == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    const char *stage = "afe";
    atomic_store(&s_stopping, false);
    atomic_store(&s_mode, DESK_VOICE_PAUSED);
    atomic_store(&s_accepting_playback, false);
    atomic_store(&s_wake_ignore_until, 0);
    atomic_store(&s_upload_generation, 0);
    atomic_store(&s_output_active, false);
    s_encoded_callback = encoded;
    s_event_callback = event;
    desk_companion_status_t status = desk_companion_afe_init(&s_feed_chunk);
    if (status == DESK_COMPANION_STATUS_OK)
    {
        stage = "microphone";
        status = lmd2718_init();
    }
    if (status == DESK_COMPANION_STATUS_OK)
    {
        stage = "speaker";
        status = ns4168_init();
    }
    if (status == DESK_COMPANION_STATUS_OK)
    {
        stage = "speaker_open";
        status = ns4168_open();
    }
    if (status != DESK_COMPANION_STATUS_OK) goto failed;
    ns4168_set_mute(true);
    stage = "opus_codec";
    esp_opus_enc_config_t encoder_config = ESP_OPUS_ENC_CONFIG_DEFAULT();
    encoder_config.sample_rate = 16000;
    encoder_config.channel = 1;
    encoder_config.bitrate = 24000;
    encoder_config.frame_duration = ESP_OPUS_ENC_FRAME_DURATION_60_MS;
    encoder_config.enable_vbr = true;
    esp_opus_dec_cfg_t decoder_config = ESP_OPUS_DEC_CONFIG_DEFAULT();
    decoder_config.sample_rate = VOICE_PLAYBACK_SAMPLE_RATE;
    decoder_config.channel = 1;
    decoder_config.frame_duration = ESP_OPUS_DEC_FRAME_DURATION_120_MS;
    int input_size = 0;
    if (esp_opus_enc_open(&encoder_config, sizeof(encoder_config), &s_encoder) != ESP_AUDIO_ERR_OK ||
        esp_opus_enc_get_frame_size(s_encoder, &input_size, &s_encoded_size) != ESP_AUDIO_ERR_OK ||
        input_size != VOICE_PCM_SAMPLES * 2 || s_encoded_size <= 0 || s_encoded_size > VOICE_PACKET_SIZE ||
        esp_opus_dec_open(&decoder_config, sizeof(decoder_config), &s_decoder) != ESP_AUDIO_ERR_OK)
    {
        status = DESK_COMPANION_STATUS_FAILURE;
        goto failed;
    }
    stage = "audio_buffers";
    s_afe_input = desk_companion_voice_buffer_alloc(s_feed_chunk * 2 * sizeof(int16_t));
    s_pcm = desk_companion_voice_buffer_alloc(VOICE_PCM_SAMPLES * 2);
    s_encoded = desk_companion_voice_buffer_alloc(s_encoded_size);
    s_decoded = desk_companion_voice_buffer_alloc(VOICE_DECODE_SAMPLES * 2);
    if (VOICE_PREBUFFER_TARGET_SAMPLES != 0)
    {
        s_prebuffer = desk_companion_voice_buffer_alloc(VOICE_PREBUFFER_CAPACITY * sizeof(*s_prebuffer));
    }
    s_received = desk_companion_voice_buffer_alloc(sizeof(voice_packet_t));
    s_enqueue = desk_companion_voice_buffer_alloc(sizeof(voice_packet_t));
    s_queue_storage = desk_companion_voice_buffer_alloc(VOICE_QUEUE_LENGTH * sizeof(voice_packet_t));
    s_playback_storage = desk_companion_voice_buffer_alloc(VOICE_PLAYBACK_QUEUE_LENGTH * sizeof(voice_playback_packet_t));
    s_playback_enqueue = desk_companion_voice_buffer_alloc(sizeof(voice_playback_packet_t));
    s_playback_received = desk_companion_voice_buffer_alloc(sizeof(voice_playback_packet_t));
    s_upload_storage = desk_companion_voice_buffer_alloc(VOICE_UPLOAD_QUEUE_LENGTH * sizeof(voice_packet_t));
    s_upload_enqueue = desk_companion_voice_buffer_alloc(sizeof(voice_packet_t));
    s_upload_received = desk_companion_voice_buffer_alloc(sizeof(voice_packet_t));
    s_done = xEventGroupCreate();
    s_enqueue_mutex = xSemaphoreCreateMutex();
    s_play_mutex = xSemaphoreCreateMutex();
    s_playback_mutex = xSemaphoreCreateMutex();
    if (s_afe_input == NULL || s_pcm == NULL || s_encoded == NULL || s_decoded == NULL ||
        (VOICE_PREBUFFER_TARGET_SAMPLES != 0 && s_prebuffer == NULL) ||
        s_received == NULL || s_enqueue == NULL || s_queue_storage == NULL || s_done == NULL ||
        s_enqueue_mutex == NULL || s_play_mutex == NULL || s_playback_mutex == NULL ||
        s_playback_storage == NULL || s_playback_enqueue == NULL || s_playback_received == NULL || s_upload_storage == NULL ||
        s_upload_enqueue == NULL || s_upload_received == NULL)
    {
        status = DESK_COMPANION_STATUS_NO_MEMORY;
        goto failed;
    }
    stage = "playback_queue";
    s_queue = xQueueCreateStatic(VOICE_QUEUE_LENGTH, sizeof(voice_packet_t), s_queue_storage, &s_queue_control);
    s_playback_queue = xQueueCreateStatic(VOICE_PLAYBACK_QUEUE_LENGTH, sizeof(voice_playback_packet_t),
                                          s_playback_storage, &s_playback_control);
    s_upload_queue = xQueueCreateStatic(VOICE_UPLOAD_QUEUE_LENGTH, sizeof(voice_packet_t),
                                       s_upload_storage, &s_upload_control);
    if (s_queue == NULL || s_playback_queue == NULL || s_upload_queue == NULL)
    {
        status = DESK_COMPANION_STATUS_NO_MEMORY;
        goto failed;
    }
    desk_companion_voice_memory_log("before_audio_tasks");
    stage = "upload_task";
    if (!desk_companion_voice_task_create(voice_upload_task, "voice_upload",
                                          VOICE_UPLOAD_STACK_SIZE, 4, &s_upload_task))
    {
        status = DESK_COMPANION_STATUS_NO_MEMORY;
        goto failed;
    }
    stage = "process_task";
    if (!desk_companion_voice_task_create(voice_process_task, "voice_process",
                                          VOICE_PROCESS_STACK_SIZE, 7, &s_process_task))
    {
        status = DESK_COMPANION_STATUS_NO_MEMORY;
        goto failed;
    }
    stage = "capture_task";
    if (!desk_companion_voice_task_create(voice_capture_task, "voice_capture",
                                          VOICE_CAPTURE_STACK_SIZE, 8, &s_capture_task))
    {
        status = DESK_COMPANION_STATUS_NO_MEMORY;
        goto failed;
    }
    stage = "play_task";
    if (!desk_companion_voice_task_create_on_core(voice_play_task, "voice_play",
                                                  VOICE_PLAY_STACK_SIZE, 6, -1, &s_play_task))
    {
        status = DESK_COMPANION_STATUS_NO_MEMORY;
        goto failed;
    }
    stage = "decode_task";
    if (!desk_companion_voice_task_create_on_core(voice_decode_task, "voice_decode",
                                                  VOICE_DECODE_STACK_SIZE, 5, -1, &s_decode_task))
    {
        status = DESK_COMPANION_STATUS_NO_MEMORY;
        goto failed;
    }
    ESP_LOGI(TAG, "Voice ready: wake interruption + device AEC, reference delay=%d ms, Opus 16k/mono/60ms",
             CONFIG_DESK_COMPANION_AEC_REFERENCE_DELAY_MS);
    ESP_LOGI(TAG, "Playback pipeline: Opus 24k/mono -> 2-frame PCM queue -> I2S 24k");
    desk_companion_voice_memory_log("voice_ready");
    return DESK_COMPANION_STATUS_OK;

failed:
    ESP_LOGE(TAG, "Voice startup failed: stage=%s status=%d", stage, (int)status);
    desk_companion_voice_memory_log(stage);
    desk_companion_voice_stop();
    return status;
}
