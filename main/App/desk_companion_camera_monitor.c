/* App 监控拍摄：唯一相机消费者，单帧 JPEG 分片走独立视频 WSS。 */
#include "desk_companion_camera_monitor.h"
#include "Desk_Companion_ov3660.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#if CONFIG_DESK_COMPANION_CAMERA_MONITOR_COPY_FRAME
#include "private/desk_companion_camera_frame_pool.h"
#endif
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define CAMERA_MONITOR_EXITED BIT0
#define CAMERA_MONITOR_CAPTURE_EXITED BIT1
#define CAMERA_MONITOR_SEND_EXITED BIT2
/* JPEG 分片头 12 字节，合计小于视频 WebSocket 的 4096 字节上限。
 * QVGA 通常一片即可发送；视频与实时音频各自持有连接和发送锁。 */
#define CAMERA_MONITOR_CHUNK 4000
#define CAMERA_MONITOR_MAX_FRAME (128 * 1024)

static const char *TAG = "desk_monitor";
static TaskHandle_t s_task;
static TaskHandle_t s_capture_task;
static TaskHandle_t s_send_task;
static EventGroupHandle_t s_events;
static QueueHandle_t s_frame_queue;
static atomic_bool s_stop;
static desk_camera_monitor_send_t s_send;
static desk_camera_monitor_event_callback_t s_event;
static atomic_uint_least64_t s_capture_us_total;
static atomic_uint_least32_t s_capture_frames;
static atomic_uint_least32_t s_dropped_frames;
#if CONFIG_DESK_COMPANION_CAMERA_MONITOR_COPY_FRAME
static desk_camera_frame_pool_t s_frame_pool;
static uint8_t *s_frame_pool_memory;
#endif

static void camera_monitor_release_frame(ov3660_frame_t *frame)
{
#if CONFIG_DESK_COMPANION_CAMERA_MONITOR_COPY_FRAME
    if (desk_camera_frame_pool_release(&s_frame_pool, frame)) return;
#endif
    ov3660_release_frame(frame);
}

typedef struct
{
    unsigned frames;
    unsigned packets;
    unsigned multipart_frames;
    size_t bytes;
    uint64_t upload_us;
    uint64_t lock_wait_us;
    uint64_t sdk_send_us;
    uint64_t queue_wait_us;
    uint32_t maximum_upload_us;
} camera_monitor_upload_stats_t;

static void camera_monitor_write_u16(uint8_t *target, uint16_t value)
{
    target[0] = (uint8_t)(value >> 8);
    target[1] = (uint8_t)value;
}

static void camera_monitor_write_u32(uint8_t *target, uint32_t value)
{
    target[0] = (uint8_t)(value >> 24);
    target[1] = (uint8_t)(value >> 16);
    target[2] = (uint8_t)(value >> 8);
    target[3] = (uint8_t)value;
}

static bool camera_monitor_send_frame(const ov3660_frame_t *frame, uint32_t frame_id,
                                      camera_monitor_upload_stats_t *stats)
{
    if (frame->length < 4 || frame->length > CAMERA_MONITOR_MAX_FRAME ||
        frame->data[0] != 0xff || frame->data[1] != 0xd8 ||
        frame->data[frame->length - 2] != 0xff || frame->data[frame->length - 1] != 0xd9) {
        ESP_LOGW(TAG, "Invalid JPEG frame: %u bytes", (unsigned)frame->length);
        return false;
    }
    uint16_t total = (uint16_t)((frame->length + CAMERA_MONITOR_CHUNK - 1) / CAMERA_MONITOR_CHUNK);
    uint8_t *packet = malloc(CAMERA_MONITOR_CHUNK + 12);
    if (packet == NULL) return false;
    memcpy(packet, "MJF0", 4);
    camera_monitor_write_u32(packet + 4, frame_id);
    camera_monitor_write_u16(packet + 10, total);
    for (uint16_t index = 0; index < total && !atomic_load(&s_stop); ++index) {
        size_t offset = (size_t)index * CAMERA_MONITOR_CHUNK;
        size_t length = frame->length - offset;
        if (length > CAMERA_MONITOR_CHUNK) length = CAMERA_MONITOR_CHUNK;
        camera_monitor_write_u16(packet + 8, index);
        memcpy(packet + 12, frame->data + offset, length);
        desk_camera_monitor_send_timing_t timing = {0};
        desk_companion_status_t status = s_send(packet, length + 12, &timing);
        stats->lock_wait_us += timing.lock_wait_us;
        stats->sdk_send_us += timing.sdk_send_us;
        ++stats->packets;
        if (status != DESK_COMPANION_STATUS_OK) {
            free(packet);
            return false;
        }
    }
    free(packet);
    return true;
}

static bool camera_monitor_upload(const ov3660_frame_t *frame, uint32_t frame_id,
                                  camera_monitor_upload_stats_t *stats)
{
    int64_t started = esp_timer_get_time();
    bool sent = camera_monitor_send_frame(frame, frame_id, stats);
    uint32_t elapsed_us = (uint32_t)(esp_timer_get_time() - started);
    stats->upload_us += elapsed_us;
    if (elapsed_us > stats->maximum_upload_us) stats->maximum_upload_us = elapsed_us;
    if (sent && !atomic_load(&s_stop)) {
        ++stats->frames;
        stats->bytes += frame->length;
        stats->multipart_frames += frame->length > CAMERA_MONITOR_CHUNK;
    }
    return sent;
}

static void camera_monitor_report_stages(const char *phase, const camera_monitor_upload_stats_t *stats,
                                         unsigned elapsed_ms)
{
    unsigned frames = stats->frames ? stats->frames : 1;
    unsigned fps_tenths = elapsed_ms ? stats->frames * 10000 / elapsed_ms : 0;
    ESP_LOGI(TAG, "Monitor stages [%s]: %u frames/%u ms, %u.%u fps, %u bytes/frame, packets=%u multipart=%u; queue=%u us/frame, lock=%u us/frame, sdk=%u us/frame, total=%u us/frame max=%u us",
             phase, stats->frames, elapsed_ms, fps_tenths / 10, fps_tenths % 10,
             (unsigned)(stats->bytes / frames), stats->packets, stats->multipart_frames,
             (unsigned)(stats->queue_wait_us / frames), (unsigned)(stats->lock_wait_us / frames),
             (unsigned)(stats->sdk_send_us / frames), (unsigned)(stats->upload_us / frames),
             (unsigned)stats->maximum_upload_us);
}

#if CONFIG_DESK_COMPANION_CAMERA_MONITOR_DIAGNOSTIC
static bool camera_monitor_measure_keep_running(void)
{
    return !atomic_load(&s_stop);
}

static bool camera_monitor_measure_limits(void)
{
    /* READY 先交给 App，使双向音频保持监控时的实际负载；诊断期间没有视频消费者。 */
    ESP_LOGI(TAG, "Monitor diagnostic phase: capture-only (2 s warmup + 30 s sample), audio active");
    if (ov3660_measure_capture(30000, camera_monitor_measure_keep_running) != DESK_COMPANION_STATUS_OK)
    {
        return false;
    }
    ov3660_frame_t borrowed = {0};
    if (atomic_load(&s_stop) || ov3660_capture(&borrowed) != DESK_COMPANION_STATUS_OK) return false;
    if (borrowed.length < 4 || borrowed.length > CAMERA_MONITOR_MAX_FRAME ||
        borrowed.data[0] != 0xff || borrowed.data[1] != 0xd8 ||
        borrowed.data[borrowed.length - 2] != 0xff || borrowed.data[borrowed.length - 1] != 0xd9)
    {
        ov3660_release_frame(&borrowed);
        return false;
    }
    uint8_t *jpeg = heap_caps_malloc(borrowed.length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ov3660_frame_t cached = {.data = jpeg, .length = borrowed.length,
                            .width = borrowed.width, .height = borrowed.height};
    if (jpeg != NULL) memcpy(jpeg, borrowed.data, borrowed.length);
    ov3660_release_frame(&borrowed);
    if (jpeg == NULL) return false;
    /* 停掉相机 DMA，消除供帧等待；缓存发送测的是这张 JPEG、当前音频负载下的能力。 */
    ov3660_deinit();
    ESP_LOGI(TAG, "Monitor diagnostic phase: send-only (30 s), camera OFF, cached JPEG=%u bytes, audio active",
             (unsigned)cached.length);
    camera_monitor_upload_stats_t stats = {0};
    int64_t started = esp_timer_get_time();
    int64_t report_started = started;
    uint32_t frame_id = 0;
    bool success = true;
    while (!atomic_load(&s_stop) && esp_timer_get_time() - started < 30000000)
    {
        if (!camera_monitor_upload(&cached, ++frame_id, &stats))
        {
            success = false;
            break;
        }
        int64_t now = esp_timer_get_time();
        if (now - report_started >= 10000000)
        {
            camera_monitor_report_stages("send-only cumulative", &stats, (unsigned)((now - started) / 1000));
            report_started = now;
        }
    }
    camera_monitor_report_stages("send-only result", &stats,
                                 (unsigned)((esp_timer_get_time() - started) / 1000));
    free(jpeg);
    if (!success || atomic_load(&s_stop)) return false;
    ESP_LOGI(TAG, "Monitor diagnostic phase: live pipeline, reinitializing camera");
    return ov3660_init_monitor() == DESK_COMPANION_STATUS_OK;
}
#endif

static void camera_monitor_capture_task(void *argument)
{
    (void)argument;
    unsigned failures = 0;
    while (!atomic_load(&s_stop)) {
        ov3660_frame_t frame = {0};
        int64_t capture_started = esp_timer_get_time();
        if (ov3660_capture(&frame) == DESK_COMPANION_STATUS_OK) {
            atomic_fetch_add(&s_capture_us_total, (uint64_t)(esp_timer_get_time() - capture_started));
            atomic_fetch_add(&s_capture_frames, 1);
#if CONFIG_DESK_COMPANION_CAMERA_MONITOR_COPY_FRAME
            /* 尽早交还驱动帧；网络等待期间只持有 App 的 PSRAM 副本。 */
            ov3660_frame_t copied = {0};
            bool copied_ok = desk_camera_frame_pool_copy(&s_frame_pool, &frame, &copied);
            ov3660_release_frame(&frame);
            if (!copied_ok)
            {
                atomic_fetch_add(&s_dropped_frames, 1);
                failures = 0;
                continue;
            }
            frame = copied;
#endif
            /* 只保留最新待发送帧；发送任务持有的帧不会被替换。 */
            if (xQueueSend(s_frame_queue, &frame, 0) != pdTRUE) {
                ov3660_frame_t stale = {0};
                if (xQueueReceive(s_frame_queue, &stale, 0) == pdTRUE) {
                    camera_monitor_release_frame(&stale);
                    atomic_fetch_add(&s_dropped_frames, 1);
                }
                if (xQueueSend(s_frame_queue, &frame, 0) != pdTRUE) {
                    camera_monitor_release_frame(&frame);
                    atomic_fetch_add(&s_dropped_frames, 1);
                }
            }
            failures = 0;
        } else {
            ++failures;
        }
        if (failures >= 3) {
            ESP_LOGE(TAG, "Monitor capture or upload failed");
            s_event(DESK_CAMERA_MONITOR_ERROR);
            break;
        }
    }
    xEventGroupSetBits(s_events, CAMERA_MONITOR_CAPTURE_EXITED);
    vTaskSuspend(NULL);
}

static void camera_monitor_send_task(void *argument)
{
    (void)argument;
    uint32_t frame_id = 0;
    TickType_t report_started = xTaskGetTickCount();
    camera_monitor_upload_stats_t stats = {0};
    while (!atomic_load(&s_stop)) {
        ov3660_frame_t frame = {0};
        int64_t queue_started = esp_timer_get_time();
        bool received = xQueueReceive(s_frame_queue, &frame, pdMS_TO_TICKS(100)) == pdTRUE;
        stats.queue_wait_us += esp_timer_get_time() - queue_started;
        if (!received) continue;
        bool sent = camera_monitor_upload(&frame, ++frame_id, &stats);
        camera_monitor_release_frame(&frame);
        if (!sent && !atomic_load(&s_stop)) {
            s_event(DESK_CAMERA_MONITOR_ERROR);
            break;
        }
        unsigned report_ms = (xTaskGetTickCount() - report_started) * portTICK_PERIOD_MS;
        if (report_ms >= 10000) {
            unsigned fps_tenths = stats.frames * 10000 / report_ms;
            uint32_t captured = atomic_exchange(&s_capture_frames, 0);
            uint64_t captured_us = atomic_exchange(&s_capture_us_total, 0);
            uint32_t dropped = atomic_exchange(&s_dropped_frames, 0);
            ESP_LOGI(TAG, "Monitor upload: %u.%u fps, %u bytes/frame; capture=%u ms, send=%u ms, dropped=%u",
                     fps_tenths / 10, fps_tenths % 10,
                     stats.frames ? (unsigned)(stats.bytes / stats.frames) : 0,
                     captured ? (unsigned)(captured_us / captured / 1000) : 0,
                     stats.frames ? (unsigned)(stats.upload_us / stats.frames / 1000) : 0,
                     (unsigned)dropped);
            unsigned capture_fps_tenths = captured * 10000 / report_ms;
            ESP_LOGI(TAG, "Monitor capture throughput: %u frames, %u.%u fps",
                     (unsigned)captured, capture_fps_tenths / 10, capture_fps_tenths % 10);
            camera_monitor_report_stages("live", &stats, report_ms);
            report_started = xTaskGetTickCount();
            memset(&stats, 0, sizeof(stats));
        }
    }
    xEventGroupSetBits(s_events, CAMERA_MONITOR_SEND_EXITED);
    vTaskSuspend(NULL);
}

static void camera_monitor_task(void *argument)
{
    (void)argument;
    bool initialized = ov3660_init_monitor() == DESK_COMPANION_STATUS_OK;
    if (!initialized) {
        s_event(DESK_CAMERA_MONITOR_ERROR);
        xEventGroupSetBits(s_events, CAMERA_MONITOR_EXITED);
        vTaskSuspend(NULL);
        return;
    }
#if CONFIG_DESK_COMPANION_CAMERA_MONITOR_DIAGNOSTIC
    s_event(DESK_CAMERA_MONITOR_READY);
    if (!camera_monitor_measure_limits())
    {
        if (!atomic_load(&s_stop)) s_event(DESK_CAMERA_MONITOR_ERROR);
        atomic_store(&s_stop, true);
        ov3660_deinit();
        xEventGroupSetBits(s_events, CAMERA_MONITOR_EXITED);
        vTaskSuspend(NULL);
        return;
    }
#endif
    atomic_store(&s_capture_us_total, 0);
    atomic_store(&s_capture_frames, 0);
    atomic_store(&s_dropped_frames, 0);
 #if CONFIG_CAMERA_CORE1
    const BaseType_t child_core = 1;
 #elif CONFIG_CAMERA_CORE0
    const BaseType_t child_core = 0;
 #else
    const BaseType_t child_core = tskNO_AFFINITY;
 #endif
    bool children_ready = xTaskCreatePinnedToCoreWithCaps(
                              camera_monitor_capture_task, "camera_capture", 4096, NULL, 3,
                              &s_capture_task, child_core,
                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
    if (children_ready) {
        children_ready = xTaskCreatePinnedToCoreWithCaps(
                             camera_monitor_send_task, "camera_send", 4096, NULL, 3,
                             &s_send_task, child_core,
                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
    }
    if (!children_ready) {
        atomic_store(&s_stop, true);
        s_event(DESK_CAMERA_MONITOR_ERROR);
    } else {
#if !CONFIG_DESK_COMPANION_CAMERA_MONITOR_DIAGNOSTIC
        s_event(DESK_CAMERA_MONITOR_READY);
#endif
    }
    while (!atomic_load(&s_stop)) vTaskDelay(pdMS_TO_TICKS(20));
    EventBits_t child_bits = 0;
    if (s_capture_task != NULL) child_bits |= CAMERA_MONITOR_CAPTURE_EXITED;
    if (s_send_task != NULL) child_bits |= CAMERA_MONITOR_SEND_EXITED;
    if (child_bits != 0) {
        xEventGroupWaitBits(s_events, child_bits, pdFALSE, pdTRUE, pdMS_TO_TICKS(10000));
    }
    if (s_capture_task != NULL) {
        vTaskDeleteWithCaps(s_capture_task);
        s_capture_task = NULL;
    }
    if (s_send_task != NULL) {
        vTaskDeleteWithCaps(s_send_task);
        s_send_task = NULL;
    }
    if (s_frame_queue != NULL) {
        ov3660_frame_t frame = {0};
        while (xQueueReceive(s_frame_queue, &frame, 0) == pdTRUE) camera_monitor_release_frame(&frame);
    }
    ov3660_deinit();
    xEventGroupSetBits(s_events, CAMERA_MONITOR_EXITED);
    vTaskSuspend(NULL);
}

desk_companion_status_t desk_camera_monitor_start(desk_camera_monitor_send_t send,
                                                   desk_camera_monitor_event_callback_t event)
{
    if (s_task != NULL || send == NULL || event == NULL) return DESK_COMPANION_STATUS_INVALID_STATE;
    s_events = xEventGroupCreate();
    if (s_events == NULL) return DESK_COMPANION_STATUS_NO_MEMORY;
    s_send = send;
    s_event = event;
    s_frame_queue = xQueueCreate(1, sizeof(ov3660_frame_t));
    if (s_frame_queue == NULL) {
        vEventGroupDelete(s_events);
        s_events = NULL;
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
#if CONFIG_DESK_COMPANION_CAMERA_MONITOR_COPY_FRAME
    /* 三槽分别容纳发送帧、最新待发送帧和正在复制的帧；不占内部 DMA RAM。 */
    s_frame_pool_memory = heap_caps_malloc(DESK_CAMERA_FRAME_POOL_SLOTS * CAMERA_MONITOR_MAX_FRAME,
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_frame_pool_memory == NULL)
    {
        vQueueDelete(s_frame_queue);
        s_frame_queue = NULL;
        vEventGroupDelete(s_events);
        s_events = NULL;
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    desk_camera_frame_pool_init(&s_frame_pool, s_frame_pool_memory, CAMERA_MONITOR_MAX_FRAME);
#endif
    atomic_store(&s_stop, false);
#if CONFIG_CAMERA_CORE1
    const BaseType_t core = 1;
#elif CONFIG_CAMERA_CORE0
    const BaseType_t core = 0;
#else
    const BaseType_t core = tskNO_AFFINITY;
#endif
    /* 语音启动后连续内部内存不足以同时容纳上传任务与相机驱动任务。 */
    if (xTaskCreatePinnedToCoreWithCaps(camera_monitor_task, "camera_monitor", 4096,
                                        NULL, 3, &s_task, core,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
#if CONFIG_DESK_COMPANION_CAMERA_MONITOR_COPY_FRAME
        free(s_frame_pool_memory);
        s_frame_pool_memory = NULL;
#endif
        vEventGroupDelete(s_events);
        s_events = NULL;
        vQueueDelete(s_frame_queue);
        s_frame_queue = NULL;
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    return DESK_COMPANION_STATUS_OK;
}

desk_companion_status_t desk_camera_monitor_stop(void)
{
    if (s_task == NULL) return DESK_COMPANION_STATUS_OK;
    atomic_store(&s_stop, true);
    if (!(xEventGroupWaitBits(s_events, CAMERA_MONITOR_EXITED, pdFALSE, pdTRUE,
                              pdMS_TO_TICKS(10000)) & CAMERA_MONITOR_EXITED)) {
        return DESK_COMPANION_STATUS_TIMEOUT;
    }
    vTaskDeleteWithCaps(s_task);
    s_task = NULL;
    vEventGroupDelete(s_events);
    s_events = NULL;
    s_send = NULL;
    s_event = NULL;
    vQueueDelete(s_frame_queue);
    s_frame_queue = NULL;
#if CONFIG_DESK_COMPANION_CAMERA_MONITOR_COPY_FRAME
    /* 协调任务确认两个消费者退出并清空队列后，才释放帧池。 */
    free(s_frame_pool_memory);
    s_frame_pool_memory = NULL;
#endif
    return DESK_COMPANION_STATUS_OK;
}
