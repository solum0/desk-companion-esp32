"""编译实际 C 源码，验证参考时序和取消代次；不模拟或验证 ESP-SR 算法效果。

用法：python tools/test_voice_host.py --cc C:/msys64/ucrt64/bin/gcc.exe
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
STUBS = {
    "freertos/FreeRTOS.h": r"""
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t TickType_t;
typedef int BaseType_t;
typedef unsigned UBaseType_t;
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) ((void)(x))
#define portEXIT_CRITICAL(x) ((void)(x))
#define portENTER_CRITICAL_ISR(x) ((void)(x))
#define portEXIT_CRITICAL_ISR(x) ((void)(x))
#define pdTRUE 1
#define pdFALSE 0
#define pdMS_TO_TICKS(x) (x)
#define portMAX_DELAY UINT32_MAX
#define BIT0 1
#define BIT1 2
#define BIT2 4
#define BIT3 8
#define BIT4 16
#define portTICK_PERIOD_MS 1
static TickType_t host_ticks;
""",
    "freertos/task.h": r"""
#pragma once
#include "FreeRTOS.h"
static inline TickType_t xTaskGetTickCount(void) { return host_ticks; }
static void (*host_delay_hook)(TickType_t ticks);
static inline void vTaskDelay(TickType_t ticks) { host_ticks += ticks; if (host_delay_hook) host_delay_hook(ticks); }
static void (*host_suspend_hook)(void *task);
static inline void vTaskSuspend(void *task) { if (host_suspend_hook) host_suspend_hook(task); }
""",
    "freertos/semphr.h": r"""
#pragma once
#include "FreeRTOS.h"
typedef void *SemaphoreHandle_t;
static inline void *xSemaphoreCreateMutex(void) { return (void *)1; }
static inline void *xSemaphoreCreateBinary(void) { return (void *)1; }
static inline int xSemaphoreTake(void *sem, TickType_t ticks) {
    (void)sem; if (ticks != portMAX_DELAY) host_ticks += ticks; return pdTRUE;
}
static inline int xSemaphoreGive(void *sem) { (void)sem; return pdTRUE; }
static inline int xSemaphoreGiveFromISR(void *sem, BaseType_t *wake) {
    (void)sem; *wake = pdFALSE; return pdTRUE;
}
static inline void vSemaphoreDelete(void *sem) { (void)sem; }
""",
    "freertos/queue.h": r"""
#pragma once
#include "FreeRTOS.h"
typedef void *QueueHandle_t;
typedef int StaticQueue_t;
static unsigned host_queue_count;
static unsigned host_encoded_backlog;
static bool host_queue_full;
static unsigned host_queue_wait;
static size_t host_item_size;
static unsigned char host_last_packet[8192];
static int (*host_receive_hook)(void *q, void *data, unsigned wait);
static int (*host_send_hook)(void *q, const void *data, unsigned wait);
static inline void *xQueueCreateStatic(unsigned n, size_t size, void *buf, void *ctl) {
    (void)n; (void)buf; host_item_size = size; return ctl;
}
static inline int xQueueReset(void *q) { (void)q; host_queue_count = 0; return pdTRUE; }
static inline int xQueueSend(void *q, const void *data, unsigned wait) {
    if (host_send_hook) return host_send_hook(q, data, wait);
    (void)q; host_queue_wait = wait;
    if (host_queue_full) return pdFALSE;
    memcpy(host_last_packet, data, host_item_size);
    ++host_queue_count; return pdTRUE;
}
static inline int xQueueReceive(void *q, void *data, unsigned wait) {
    if (host_receive_hook) return host_receive_hook(q, data, wait);
    (void)q; (void)data; (void)wait; return pdFALSE;
}
static inline unsigned uxQueueMessagesWaiting(void *q) { (void)q; return host_encoded_backlog; }
static inline void vQueueDelete(void *q) { (void)q; }
""",
    "freertos/event_groups.h": r"""
#pragma once
#include "FreeRTOS.h"
typedef void *EventGroupHandle_t;
typedef unsigned EventBits_t;
static inline void *xEventGroupCreate(void) { return (void *)1; }
static inline void vEventGroupDelete(void *g) { (void)g; }
static inline unsigned xEventGroupSetBits(void *g, unsigned bits) { (void)g; return bits; }
static inline unsigned xEventGroupWaitBits(void *g, unsigned bits, int a, int b, unsigned c) {
    (void)g; (void)a; (void)b; (void)c; return bits;
}
""",
    "esp_log.h": "#pragma once\nstatic unsigned host_log_warnings;\n#define ESP_LOGI(...) ((void)0)\n#define ESP_LOGW(...) (++host_log_warnings)\n#define ESP_LOGE(...) ((void)0)\n",
    "esp_heap_caps.h": "#pragma once\n#include <stdlib.h>\n#define MALLOC_CAP_INTERNAL 1\n#define MALLOC_CAP_8BIT 2\n#define heap_caps_calloc(a,b,c) calloc(a,b)\n",
    "sdkconfig.h": """#pragma once
#define CONFIG_DESK_COMPANION_AEC_REFERENCE_DELAY_MS 0
#ifndef CONFIG_DESK_COMPANION_PLAYBACK_PREBUFFER_MS
#define CONFIG_DESK_COMPANION_PLAYBACK_PREBUFFER_MS 180
#endif
#define CONFIG_DESK_COMPANION_PLAYBACK_PREBUFFER_TIMEOUT_MS 300
""",
}

REFERENCE_TEST = r"""
#include <assert.h>
#include <stdio.h>
#include "main/Impl/Desk_Companion_ns4168.c"
static void output(unsigned block, bool muted) {
    int16_t pcm[REFERENCE_FRAME_SAMPLES];
    for (int i = 0; i < REFERENCE_FRAME_SAMPLES; ++i) pcm[i] = block * REFERENCE_FRAME_SAMPLES + i;
    s_muted = muted;
    speaker_dma_complete(pcm, REFERENCE_FRAME_SAMPLES, (block + 1) * 15000, NULL);
    memset(pcm, 0, sizeof(pcm)); /* DMA 清零/复用不能修改已经记录的参考。 */
}
int main(void) {
    s_reference = calloc(REFERENCE_HISTORY_FRAMES, sizeof(*s_reference));
    s_reference_ready = (void *)1;
    int16_t pcm[160];
    assert(ns4168_read_reference(pcm, 160, 10000, 0) == 0);
    for (int i = 0; i < 160; ++i) assert(pcm[i] == 0);
    for (unsigned block = 0; block < 50; ++block) output(block, false);
    /* 15 ms TX 与 10 ms RX 的全部相位、跨块拼接和历史环绕。 */
    for (int phase = 0; phase < 15000; ++phase) {
        int64_t end = 705000 + phase;
        assert(ns4168_read_reference(pcm, 160, end, 0) == 160);
        for (int i = 0; i < 160; ++i)
            assert(pcm[i] == (end * 6 - 160 * 375 + i * 375) / 250);
    }
    /* 相邻 TX 回调相差 80 us 抖动时，连续 DMA 的交界不应误报缺一个采样。 */
    s_reference[(s_reference_head + REFERENCE_HISTORY_FRAMES - 1 - 4) % REFERENCE_HISTORY_FRAMES].end_time_us -= 40;
    s_reference[(s_reference_head + REFERENCE_HISTORY_FRAMES - 1 - 3) % REFERENCE_HISTORY_FRAMES].end_time_us += 40;
    assert(ns4168_read_reference(pcm, 160, 695000, 0) == 160);
    /* 真正超过一个采样周期的 DMA 时间空洞仍须暴露出来。 */
    s_reference[(s_reference_head + REFERENCE_HISTORY_FRAMES - 1 - 3) % REFERENCE_HISTORY_FRAMES].end_time_us += 2000;
    assert(ns4168_read_reference(pcm, 160, 695000, 0) < 160);
    s_reference[(s_reference_head + REFERENCE_HISTORY_FRAMES - 1 - 4) % REFERENCE_HISTORY_FRAMES].end_time_us += 40;
    s_reference[(s_reference_head + REFERENCE_HISTORY_FRAMES - 1 - 3) % REFERENCE_HISTORY_FRAMES].end_time_us -= 2040;
    assert(ns4168_read_reference(pcm, 160, 750000, 100) == 160);
    for (int i = 0; i < 160; ++i) assert(pcm[i] == 15360 + i * 3 / 2);
    assert(ns4168_read_reference(pcm, 160, 10000, 0) == 0); /* 过期历史补零。 */
    output(50, true);
    assert(ns4168_read_reference(pcm, 160, 765000, 0) == 160);
    for (int i = 0; i < 160; ++i) assert(pcm[i] == 0);
    assert(ns4168_read_reference(pcm, 160, 750000, 0) == 160);
    for (int i = 0; i < 160; ++i) assert(pcm[i] == 17760 + i * 3 / 2); /* 保留静音前的回声尾音参考。 */
    assert(ns4168_read_reference(pcm, 160, 950000, 0) == 0); /* 无 TX 回调，超时有界。 */
    free(s_reference);
    puts("PASS reference: 15000 phases, DMA boundary jitter, real gap, wrap, delay, mute/tail");
}
"""

CANCEL_TEST = r"""
#include <assert.h>
#include <stdio.h>
#include "main/Middleware/Desk_Companion_voice.c"
static unsigned host_cancels, host_writes, host_unmutes;
static bool host_cancel_during_write;
static int host_drop_monitor(void *queue, void *data, unsigned wait) {
    assert(queue == s_upload_queue && wait == 0);
    memset(data, 0xee, sizeof(voice_packet_t));
    host_queue_full = false;
    host_encoded_backlog = VOICE_UPLOAD_QUEUE_LENGTH - 1;
    return pdTRUE;
}
desk_companion_status_t ns4168_cancel(void) { ++host_cancels; return DESK_COMPANION_STATUS_OK; }
void ns4168_set_mute(bool muted) { if (!muted) ++host_unmutes; }
desk_companion_status_t ns4168_write(const uint8_t *pcm, size_t count) {
    (void)pcm; assert(count <= 480); ++host_writes;
    if (host_cancel_during_write) { atomic_fetch_add(&s_generation, 1); host_cancel_during_write = false; }
    return DESK_COMPANION_STATUS_OK;
}
int main(void) {
    s_queue = s_enqueue_mutex = s_play_mutex = (void *)1;
    s_enqueue = calloc(1, sizeof(*s_enqueue)); host_item_size = sizeof(*s_enqueue);
    uint8_t packet[] = {1, 2, 3}; int16_t pcm[960] = {0};
    for (unsigned iteration = 0; iteration < 100; ++iteration) {
        uint32_t old = desk_companion_voice_begin_playback();
        assert(atomic_load(&s_mode) == DESK_VOICE_SPEAKING);
        assert(desk_companion_voice_receive(packet, sizeof(packet), old) == DESK_COMPANION_STATUS_OK);
        assert(host_queue_count == 1);
        desk_companion_voice_flush();
        assert(host_queue_count == 0 && !atomic_load(&s_accepting_playback));
        unsigned writes = host_writes, unmutes = host_unmutes;
        assert(voice_write_pcm(pcm, 960, old) == DESK_COMPANION_STATUS_INVALID_STATE);
        assert(host_writes == writes && host_unmutes == unmutes);
        assert(desk_companion_voice_receive(packet, sizeof(packet), old) == DESK_COMPANION_STATUS_OK);
        assert(desk_companion_voice_finish_playback(old) == DESK_COMPANION_STATUS_OK);
        assert(host_queue_count == 0);
        uint32_t current = desk_companion_voice_begin_playback();
        desk_companion_voice_receive(packet, sizeof(packet), old); /* 新回答期间旧包/旧 stop 不能插入。 */
        desk_companion_voice_finish_playback(old);
        assert(host_queue_count == 0);
        desk_companion_voice_receive(packet, sizeof(packet), current);
        assert(host_queue_count == 1 && ((voice_packet_t *)host_last_packet)->generation == current);
        host_cancel_during_write = true;
        assert(voice_write_pcm(pcm, 960, current) == DESK_COMPANION_STATUS_INVALID_STATE);
        assert(host_writes == writes + 1); /* 写第一块期间取消，后续块不再输出。 */
        desk_companion_voice_flush();
    }
    assert(host_cancels == 400);
    uint32_t ring_generation = desk_companion_voice_begin_playback();
    pcm[0] = -23456;
    assert(desk_companion_voice_receive_pcm(pcm, 960, ring_generation) == DESK_COMPANION_STATUS_OK);
    pcm[0] = 123;
    voice_packet_t *ring_packet = (voice_packet_t *)host_last_packet;
    int16_t copied;
    memcpy(&copied, ring_packet->data, sizeof(copied));
    assert(ring_packet->raw_pcm && ring_packet->length == 1920 && copied == -23456);
    assert(desk_companion_voice_receive_pcm(pcm, 2049, ring_generation) == DESK_COMPANION_STATUS_INVALID_ARGUMENT);
    assert(desk_companion_voice_receive_pcm(NULL, 1, ring_generation) == DESK_COMPANION_STATUS_INVALID_ARGUMENT);
    desk_companion_voice_flush();
    assert(desk_companion_voice_receive_pcm(pcm, 960, ring_generation) == DESK_COMPANION_STATUS_OK && host_queue_count == 0);
    free(s_enqueue);
    s_upload_queue = (void *)2;
    s_upload_enqueue = calloc(1, sizeof(*s_upload_enqueue));
    host_item_size = sizeof(*s_upload_enqueue);
    desk_companion_voice_set_mode(DESK_VOICE_LISTENING);
    uint32_t listen = atomic_load(&s_upload_generation);
    assert(voice_queue_upload(packet, sizeof(packet), listen));
    assert(host_queue_wait == 0 && voice_upload_current(listen));
    packet[0] = 9;
    assert(((voice_packet_t *)host_last_packet)->data[0] == 1); /* 借用的编码缓冲已复制。 */
    host_queue_full = true;
    assert(!voice_queue_upload(packet, sizeof(packet), listen));
    assert(host_queue_wait == 0); /* 上传阻塞不能反向等待 AFE。 */
    desk_companion_voice_set_mode(DESK_VOICE_SPEAKING);
    assert(!voice_upload_current(listen));
    desk_companion_voice_set_mode(DESK_VOICE_LISTENING);
    assert(!voice_upload_current(listen)); /* 新一轮聆听不发送旧帧。 */
    desk_companion_voice_set_mode(DESK_VOICE_MONITOR);
    uint32_t monitor = atomic_load(&s_upload_generation);
    host_encoded_backlog = VOICE_UPLOAD_QUEUE_LENGTH;
    host_receive_hook = host_drop_monitor;
    assert(voice_queue_upload(packet, sizeof(packet), monitor));
    assert(host_queue_wait == 0 && voice_upload_current(monitor));
    assert(((voice_packet_t *)host_last_packet)->data[0] == 9);
    assert(((voice_packet_t *)host_last_packet)->generation == monitor);
    desk_companion_voice_set_mode(DESK_VOICE_WAKE_STANDBY);
    assert(!voice_upload_current(monitor));
    atomic_store(&s_stopping, true);
    assert(!voice_upload_current(atomic_load(&s_upload_generation)));
    free(s_upload_enqueue);
    puts("PASS cancellation: 100 restart cycles, stale packets/stop, stale PCM, cancellation between blocks");
    puts("PASS upload isolation: borrowed PCM copy, nonblocking full queue, stale listening epochs, stopping");
}
"""


PREBUFFER_TEST = r"""
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include "main/Middleware/Desk_Companion_voice.c"
static int16_t host_output[20000];
static size_t host_output_count;
static TickType_t host_first_write;
static unsigned host_unmutes, host_drained;
static jmp_buf host_task_done;
typedef struct {
    unsigned at_ms;
    unsigned samples;
    uint32_t generation;
    int16_t value;
} host_frame_t;
static const host_frame_t *host_script;
static size_t host_script_count, host_script_index;
static unsigned host_time;
static TickType_t host_tick_base;
void ns4168_set_mute(bool muted) { if (!muted) ++host_unmutes; }
desk_companion_status_t ns4168_write(const uint8_t *pcm, size_t length) {
    assert(length <= 480);
    assert(host_output_count + length / 2 <= sizeof(host_output) / sizeof(host_output[0]));
    if (!host_output_count) host_first_write = host_ticks;
    memcpy(host_output + host_output_count, pcm, length);
    host_output_count += length / 2;
    return DESK_COMPANION_STATUS_OK;
}
esp_audio_err_t esp_opus_dec_reset(void *decoder) { (void)decoder; return ESP_AUDIO_ERR_OK; }
esp_audio_err_t esp_opus_dec_decode(void *decoder, esp_audio_dec_in_raw_t *raw,
                                  esp_audio_dec_out_frame_t *frame, esp_audio_dec_info_t *info) {
    (void)decoder;
    unsigned count = raw->buffer[0] | ((unsigned)raw->buffer[1] << 8);
    assert(count * 2 <= frame->len);
    int16_t *pcm = (int16_t *)frame->buffer;
    for (unsigned i = 0; i < count; ++i) pcm[i] = raw->buffer[2] * 2;
    raw->consumed = raw->len;
    frame->decoded_size = count * 2;
    info->channel = 1; info->sample_rate = 24000;
    return ESP_AUDIO_ERR_OK;
}
static void host_notify(desk_voice_event_t event, uint32_t generation) {
    assert(generation == atomic_load(&s_generation));
    assert(event == DESK_VOICE_PLAYBACK_DRAINED);
    ++host_drained;
}
static void host_suspend(void *task) { (void)task; longjmp(host_task_done, 1); }
static int host_receive(void *queue, void *data, unsigned wait) {
    assert(queue == s_playback_queue);
    if (host_script_index == host_script_count) {
        atomic_store(&s_stopping, true);
        return pdFALSE;
    }
    const host_frame_t *frame = &host_script[host_script_index];
    if (frame->at_ms > host_time + wait) {
        host_time += wait;
        host_ticks = host_tick_base + host_time;
        return pdFALSE;
    }
    host_time = frame->at_ms;
    host_ticks = host_tick_base + host_time;
    atomic_store(&s_generation, frame->generation);
    voice_playback_packet_t *packet = data;
    packet->generation = frame->generation;
    packet->sample_count = frame->samples;
    for (unsigned i = 0; i < frame->samples; ++i) packet->samples[i] = frame->value * 2;
    ++host_script_index;
    return pdTRUE;
}
static void run_script(const host_frame_t *frames, size_t count, TickType_t base) {
    desk_companion_voice_set_volume(50);
    host_script = frames; host_script_count = count; host_script_index = 0;
    host_time = 0; host_ticks = host_tick_base = base;
    host_output_count = host_unmutes = host_drained = 0;
    host_log_warnings = 0;
    atomic_store(&s_output_active, false);
    atomic_store(&s_stopping, false);
    atomic_store(&s_generation, 1);
    atomic_store(&s_accepting_playback, true);
    s_event_callback = host_notify;
    host_receive_hook = host_receive;
    host_suspend_hook = host_suspend;
    if (!setjmp(host_task_done)) voice_play_task(NULL);
    assert(host_script_index == count);
}
static void expect_value(size_t offset, size_t count, int16_t value) {
    for (size_t i = offset; i < offset + count; ++i) assert(host_output[i] == value);
}
int main(void) {
    s_play_mutex = (void *)1;
    s_playback_queue = (void *)2;
    s_playback_received = calloc(1, sizeof(*s_playback_received));
    atomic_store(&s_generation, 1);
    voice_prebuffer_t buffer;
    voice_prebuffer_reset(&buffer, 1);
    int16_t pcm[VOICE_DECODE_SAMPLES];
    desk_companion_voice_set_volume(100); /* 辅助函数的预缓冲顺序检查使用原幅度。 */
    for (unsigned i = 0; i < VOICE_DECODE_SAMPLES; ++i) pcm[i] = 7;
#if CONFIG_DESK_COMPANION_PLAYBACK_PREBUFFER_MS == 0
    assert(s_prebuffer == NULL);
    assert(voice_prebuffer_write(&buffer, pcm, 960) == DESK_COMPANION_STATUS_OK);
    assert(host_output_count == 960 && buffer.started && buffer.buffered_samples == 0);
    puts("PASS prebuffer disabled: immediate PCM output without a buffer allocation");
#else
    s_prebuffer = calloc(VOICE_PREBUFFER_CAPACITY, sizeof(*s_prebuffer));
    /* 不同包时长：20 + 120 + 120 ms；验证跨目标帧完整保留和样本顺序。 */
    assert(voice_prebuffer_write(&buffer, pcm, 480) == DESK_COMPANION_STATUS_OK);
    assert(voice_prebuffer_write(&buffer, pcm, VOICE_DECODE_SAMPLES) == DESK_COMPANION_STATUS_OK);
    assert(host_output_count == 0 && host_unmutes == 0);
    for (unsigned i = 0; i < VOICE_DECODE_SAMPLES; ++i) pcm[i] = 9;
    assert(voice_prebuffer_write(&buffer, pcm, VOICE_DECODE_SAMPLES) == DESK_COMPANION_STATUS_OK);
    assert(host_output_count == 6240 && buffer.started && buffer.buffered_samples == 0);
    expect_value(0, 3360, 7); expect_value(3360, 2880, 9);
    assert(voice_prebuffer_write(&buffer, pcm, 240) == DESK_COMPANION_STATUS_OK);
    assert(host_output_count == 6480); /* 已启动后不再次预缓冲。 */
    voice_prebuffer_reset(&buffer, 1);
    assert(voice_prebuffer_write(&buffer, pcm, VOICE_PREBUFFER_CAPACITY + 1) ==
           DESK_COMPANION_STATUS_INVALID_ARGUMENT);
    assert(buffer.buffered_samples == 0);
    /* 预缓冲期间取消，旧缓存不能开功放或输出。 */
    assert(voice_prebuffer_write(&buffer, pcm, 960) == DESK_COMPANION_STATUS_OK);
    atomic_store(&s_generation, 2);
    unsigned unmutes = host_unmutes;
    assert(voice_prebuffer_start(&buffer, "test") == DESK_COMPANION_STATUS_INVALID_STATE);
    assert(host_output_count == 6480 && host_unmutes == unmutes);
    const host_frame_t normal[] = {{0,1440,1,1}, {60,1440,1,2}, {120,1440,1,3}, {180,0,1,0}};
    run_script(normal, 4, 0);
    assert(host_first_write == 120 && host_output_count == 7200 && host_drained == 1);
    expect_value(0,1440,1); expect_value(1440,1440,2); expect_value(2880,1440,3); expect_value(4320,2880,0);
    const host_frame_t short_answer[] = {{0,1440,1,4}, {10,0,1,0}};
    run_script(short_answer, 2, 0);
    assert(host_first_write == 10 && host_output_count == 4320 && host_drained == 1);
    expect_value(0,1440,4); expect_value(1440,2880,0);
    const host_frame_t empty[] = {{0,0,1,0}};
    run_script(empty, 1, 0);
    assert(host_output_count == 0 && host_unmutes == 0 && host_drained == 1);
    const host_frame_t timeout[] = {{0,1440,1,5}, {400,1440,1,6}, {450,0,1,0}};
    run_script(timeout, 3, 0);
    assert(host_first_write == 300 && host_output_count == 5760 && host_drained == 1);
    expect_value(0,1440,5); expect_value(1440,1440,6); expect_value(2880,2880,0);
    run_script(timeout, 3, UINT32_MAX - 50);
    assert(host_first_write == (TickType_t)(UINT32_MAX - 50 + 300));
    const host_frame_t stalled[] = {{0,1440,1,1}, {60,1440,1,2}, {120,1440,1,3},
                                    {600,0,1,0}};
    host_encoded_backlog = 0;
    run_script(stalled, 4, 0);
    assert(host_log_warnings == 0); /* 上游句间/结束标记等待不应报告解码阻塞。 */
    host_encoded_backlog = 1;
    run_script(stalled, 4, 0);
    assert(host_log_warnings == 1); /* 编码队列积压 300 ms 才报告 PCM 断供。 */
    host_encoded_backlog = 0;
    /* 新代次在 xQueueReceive 阻塞期间到达；旧的首帧必须丢弃。 */
    const host_frame_t restart[] = {{0,1440,1,1}, {60,1440,2,7}, {120,1440,2,8},
                                  {180,1440,2,9}, {200,0,2,0}};
    run_script(restart, 5, 0);
    assert(host_first_write == 180 && host_output_count == 7200 && host_drained == 1);
    expect_value(0,1440,7); expect_value(1440,1440,8); expect_value(2880,1440,9);
    const host_frame_t stop_pending[] = {{0,1440,1,1}};
    run_script(stop_pending, 1, 0);
    assert(host_output_count == 0 && host_unmutes == 0);
    free(s_prebuffer);
    puts("PASS prebuffer: variable frame sizes/order, capacity, cancel, target, short/empty answer, timeout/wrap, restart during receive, stopping");
#endif
    free(s_playback_received);
}
"""

DECODE_TEST = r"""
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include "main/Middleware/Desk_Companion_voice.c"
typedef struct {
    uint32_t generation;
    unsigned count, value, mode;
    bool make_current;
} host_encoded_t;
static const host_encoded_t *host_script;
static size_t host_script_count, host_script_index;
static voice_playback_packet_t host_packets[16];
static unsigned host_sent, host_resets, host_errors, host_delays;
static unsigned host_full_attempts, host_delay_action;
static jmp_buf host_done;
desk_companion_status_t ns4168_cancel(void) { return DESK_COMPANION_STATUS_OK; }
esp_audio_err_t esp_opus_dec_reset(void *decoder) {
    (void)decoder; ++host_resets; return ESP_AUDIO_ERR_OK;
}
esp_audio_err_t esp_opus_dec_decode(void *decoder, esp_audio_dec_in_raw_t *raw,
                                  esp_audio_dec_out_frame_t *frame, esp_audio_dec_info_t *info) {
    (void)decoder;
    unsigned count = raw->buffer[0] | ((unsigned)raw->buffer[1] << 8);
    unsigned mode = raw->buffer[3];
    assert(count * 2 <= frame->len);
    for (unsigned i = 0; i < count; ++i) ((int16_t *)frame->buffer)[i] = raw->buffer[2];
    raw->consumed = raw->len;
    frame->decoded_size = count * 2;
    info->channel = 1; info->sample_rate = 24000;
    if (mode == 1) desk_companion_voice_flush(); /* 解码期间取消。 */
    if (mode == 2) return ESP_AUDIO_ERR_FAIL;
    if (mode == 3) info->sample_rate = 16000;
    if (mode == 4) frame->decoded_size = 0;
    if (mode == 5) --raw->consumed;
    if (mode == 6) --frame->decoded_size;
    if (mode == 7) frame->decoded_size = VOICE_DECODE_SAMPLES * 2 + 2;
    return ESP_AUDIO_ERR_OK;
}
static void host_event(desk_voice_event_t event, uint32_t generation) {
    assert(event == DESK_VOICE_ERROR && generation == atomic_load(&s_generation));
    ++host_errors;
}
static void host_suspend(void *task) { (void)task; longjmp(host_done, 1); }
static int host_receive(void *queue, void *data, unsigned wait) {
    assert(queue == s_queue && wait == 100);
    if (host_script_index == host_script_count) {
        atomic_store(&s_stopping, true); return pdFALSE;
    }
    const host_encoded_t *input = &host_script[host_script_index++];
    if (input->make_current) atomic_store(&s_generation, input->generation);
    voice_packet_t *packet = data;
    packet->generation = input->generation;
    packet->raw_pcm = input->mode == 8;
    if (packet->raw_pcm) {
        packet->length = input->count * sizeof(int16_t);
        for (unsigned i = 0; i < input->count; ++i) {
            int16_t sample = (i & 1) ? -12345 : 23456;
            memcpy(packet->data + i * sizeof(sample), &sample, sizeof(sample));
        }
        return pdTRUE;
    }
    packet->length = input->count ? 4 : 0;
    packet->data[0] = input->count & 255; packet->data[1] = input->count >> 8;
    packet->data[2] = input->value; packet->data[3] = input->mode;
    return pdTRUE;
}
static int host_send(void *queue, const void *data, unsigned wait) {
    assert(queue == s_playback_queue && wait == 0);
    if (host_full_attempts) { --host_full_attempts; return pdFALSE; }
    assert(host_sent < 16);
    memcpy(&host_packets[host_sent++], data, sizeof(voice_playback_packet_t));
    return pdTRUE;
}
static void host_delay(TickType_t ticks) {
    assert(ticks == 10); ++host_delays;
    if (host_delay_action == 1) desk_companion_voice_flush();
    if (host_delay_action == 2) atomic_store(&s_stopping, true);
}
static void run(const host_encoded_t *script, size_t count, unsigned full, unsigned action) {
    host_script = script; host_script_count = count; host_script_index = 0;
    host_sent = host_resets = host_errors = host_delays = host_ticks = 0;
    host_full_attempts = full; host_delay_action = action;
    atomic_store(&s_generation, 1); atomic_store(&s_stopping, false);
    host_receive_hook = host_receive; host_send_hook = host_send;
    host_delay_hook = host_delay; host_suspend_hook = host_suspend;
    s_event_callback = host_event;
    if (!setjmp(host_done)) voice_decode_task(NULL);
}
int main(void) {
    s_queue = (void *)1; s_playback_queue = (void *)2;
    s_enqueue_mutex = s_play_mutex = s_playback_mutex = (void *)3;
    s_received = calloc(1, sizeof(*s_received));
    s_decoded = calloc(VOICE_DECODE_SAMPLES, sizeof(*s_decoded));
    s_playback_enqueue = calloc(1, sizeof(*s_playback_enqueue));
    const host_encoded_t local_ring[] = {{1,1920,0,8,false}, {1,640,0,8,false}, {1,0,0,0,false}};
    run(local_ring, 3, 0, 0);
    assert(host_sent == 3 && host_resets == 0 && host_errors == 0);
    for (unsigned i = 0; i < 1920; ++i) assert(host_packets[0].samples[i] == ((i & 1) ? -12345 : 23456));
    assert(host_packets[1].sample_count == 640 && host_packets[2].sample_count == 0);
    const host_encoded_t late_ring[] = {{0,1920,0,8,false}, {0,0,0,0,false}};
    run(late_ring, 2, 0, 0);
    assert(host_sent == 0 && host_resets == 0);
    run(local_ring, 3, 99, 1);
    assert(host_sent == 0 && host_delays == 1); /* PCM cancels while queue is full */
    puts("PASS local ringtone: signed PCM copied unchanged, FIFO/end, no Opus decode, stale/full-queue cancellation");
    const host_encoded_t normal[] = {{1,960,21,0,false}, {1,1920,42,0,false}, {1,0,0,0,false}};
    run(normal, 3, 3, 0);
    assert(host_sent == 3 && host_resets == 1 && host_errors == 0 && host_delays == 3);
    assert(host_packets[0].sample_count == 960 && host_packets[1].sample_count == 1920);
    assert(host_packets[2].sample_count == 0);
    for (unsigned i = 0; i < 960; ++i) assert(host_packets[0].samples[i] == 21);
    for (unsigned i = 0; i < 1920; ++i) assert(host_packets[1].samples[i] == 42);
    /* 解码时取消；旧 PCM/结束标记丢弃，新回答重置解码器。 */
    const host_encoded_t cancelled[] = {{1,960,9,1,false}, {1,0,0,0,false},
        {2,960,23,0,false}, {2,0,0,0,false}};
    run(cancelled, 4, 0, 0);
    assert(host_sent == 2 && host_resets == 2 && host_errors == 0);
    assert(host_packets[0].generation == 2 && host_packets[0].samples[0] == 23);
    assert(host_packets[1].generation == 2 && host_packets[1].sample_count == 0);
    /* 队列满时，flush 和 stop 均在下一次重试前退出，不发送迟到 PCM。 */
    run(normal, 3, 99, 1);
    assert(host_sent == 0 && host_delays == 1 && host_errors == 0 && host_script_index == 3);
    run(normal, 3, 99, 2);
    assert(host_sent == 0 && host_delays == 1 && host_errors == 0 && host_script_index == 1);
    const host_encoded_t bad[] = {{1,960,1,2,false}, {1,960,1,3,false}, {1,960,1,4,false},
        {1,960,1,5,false}, {1,960,1,6,false}, {1,960,1,7,false}, {1,0,0,0,false}};
    run(bad, 7, 0, 0);
    assert(host_errors == 5 && host_sent == 1 && host_packets[0].sample_count == 0);
    /* 未修改代次的迟到包不会解码，跨代次的第一帧才重置解码器。 */
    const host_encoded_t stale[] = {{0,960,1,0,false}, {2,960,51,0,true}, {2,0,0,0,false}};
    run(stale, 3, 0, 0);
    assert(host_resets == 1 && host_sent == 2 && host_packets[0].samples[0] == 51);
    atomic_store(&s_stopping, false);
    assert(voice_queue_pcm(NULL, 1, 2) == DESK_COMPANION_STATUS_INVALID_ARGUMENT);
    assert(voice_queue_pcm(s_decoded, VOICE_DECODE_SAMPLES + 1, 2) == DESK_COMPANION_STATUS_INVALID_ARGUMENT);
    free(s_received); free(s_decoded); free(s_playback_enqueue);
    puts("PASS decode/PCM queue: unscaled FIFO/end marker, full-queue backpressure, decode/queue cancellation, stop, stale generation, invalid/empty decode");
}
"""

VOLUME_TEST = r"""
#include <assert.h>
#include <stdio.h>
#include "main/Middleware/Desk_Companion_voice.c"
static int16_t host_output[960];
static size_t host_count;
static bool host_change_volume;
void ns4168_set_mute(bool muted) { (void)muted; }
desk_companion_status_t ns4168_write(const uint8_t *pcm, size_t length) {
    assert(length <= 480 && host_count + length / 2 <= 960);
    memcpy(host_output + host_count, pcm, length);
    host_count += length / 2;
    if (host_change_volume) {
        host_change_volume = false;
        desk_companion_voice_set_volume(0);
    }
    return DESK_COMPANION_STATUS_OK;
}
static void output(const int16_t *pcm, uint8_t volume) {
    host_count = 0;
    atomic_store(&s_output_active, false);
    desk_companion_voice_set_volume(volume);
    assert(voice_write_pcm(pcm, 960, 0) == DESK_COMPANION_STATUS_OK);
    assert(host_count == 960);
}
int main(void) {
    s_play_mutex = (void *)1;
    assert(desk_companion_voice_get_volume() == 50);
    int16_t pcm[960], original[960];
    for (unsigned i = 0; i < 960; ++i) pcm[i] = i % 2 ? INT16_MIN : INT16_MAX;
    memcpy(original, pcm, sizeof(pcm));
    output(pcm, 50);
    for (unsigned i = 0; i < 960; ++i) assert(host_output[i] == pcm[i] / 2);
    output(pcm, 100);
    assert(memcmp(host_output, pcm, sizeof(pcm)) == 0);
    output(pcm, 255);
    assert(desk_companion_voice_get_volume() == 100);
    assert(memcmp(host_output, pcm, sizeof(pcm)) == 0);
    output(pcm, 0);
    for (unsigned i = 0; i < 960; ++i) assert(host_output[i] == 0);
    assert(memcmp(original, pcm, sizeof(pcm)) == 0);
    /* 一次长写期间修改目标：下一 10 ms 块开始渐变，20 ms 内到零。 */
    for (unsigned i = 0; i < 960; ++i) pcm[i] = 32000;
    host_change_volume = true;
    output(pcm, 100);
    for (unsigned i = 0; i < 240; ++i) assert(host_output[i] == 32000);
    for (unsigned i = 240; i < 720; ++i) {
        assert(host_output[i] >= 0);
        assert(host_output[i - 1] - host_output[i] <= 67);
        assert(host_output[i] <= host_output[i - 1]);
    }
    for (unsigned i = 720; i < 960; ++i) assert(host_output[i] == 0);
    /* 已静音的回答中再升音量，不需要重启播放。 */
    host_count = 0;
    desk_companion_voice_set_volume(100);
    assert(voice_write_pcm(pcm, 960, 0) == DESK_COMPANION_STATUS_OK);
    assert(host_output[0] == 67 && host_output[479] == 32000);
    for (unsigned i = 1; i < 480; ++i) assert(host_output[i] - host_output[i - 1] <= 67);
    puts("PASS volume: default half gain, full int16 range, clamp, zero, unmodified input, live down/up ramp");
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=shutil.which("gcc"))
    args = parser.parse_args()
    if not args.cc:
        parser.error("需要主机 GCC，使用 --cc 指定路径")
    codec = ROOT / "managed_components/espressif__esp_audio_codec/include"
    includes = [ROOT, ROOT / "main/Impl", ROOT / "main/Impl/private", ROOT / "main/Middleware",
                codec, codec / "encoder", codec / "encoder/impl", codec / "decoder", codec / "decoder/impl"]
    env = os.environ.copy()
    env["PATH"] = str(Path(args.cc).resolve().parent) + os.pathsep + env["PATH"]
    with tempfile.TemporaryDirectory(prefix="desk-voice-test-") as directory:
        work = Path(directory)
        for name, source in STUBS.items():
            path = work / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(source, encoding="utf-8")
        for name, source, flags in [("reference", REFERENCE_TEST, []),
                                    ("cancellation", CANCEL_TEST, []),
                                    ("decode_queue", DECODE_TEST, []),
                                    ("volume", VOLUME_TEST, []),
                                    ("prebuffer", PREBUFFER_TEST, []),
                                    ("prebuffer_disabled", PREBUFFER_TEST,
                                     ["-DCONFIG_DESK_COMPANION_PLAYBACK_PREBUFFER_MS=0"])]:
            path = work / f"{name}.c"
            path.write_text(source, encoding="utf-8")
            executable = work / (name + (".exe" if os.name == "nt" else ""))
            command = [args.cc, "-std=c11", "-O2", "-fwhole-program", "-ffunction-sections", "-fdata-sections",
                       "-Wl,--gc-sections", "-I", str(work)]
            for include in includes:
                command += ["-I", str(include)]
            subprocess.run(command + flags + [str(path), "-o", str(executable)], env=env, check=True)
            subprocess.run([str(executable)], env=env, check=True, timeout=10)


if __name__ == "__main__":
    main()
