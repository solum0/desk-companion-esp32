"""编译实际显示回调，验证 DMA/等待时序、块坐标和失败恢复；不模拟实机性能。"""
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CC = "C:/msys64/ucrt64/bin/gcc.exe"

STUBS = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#define IRAM_ATTR
#define CONFIG_DESK_COMPANION_LCD_DIAGNOSTIC 1
#define BOARD_LCD_WIDTH 240
#define BOARD_LCD_HEIGHT 320
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
#define MALLOC_CAP_DMA 4
#define portMAX_DELAY UINT32_MAX
#define pdFALSE 0
#define pdTRUE 1
#define ESP_OK 0
static void host_log(const char *tag, const char *format, ...) { (void)tag; (void)format; }
#define ESP_LOGE(tag, ...) host_log(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) host_log(tag, __VA_ARGS__)
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
#define portENTER_CRITICAL_ISR(lock) ((void)(lock))
#define portEXIT_CRITICAL_ISR(lock) ((void)(lock))
typedef int BaseType_t;
typedef int esp_err_t;
typedef int portMUX_TYPE;
typedef void *esp_lcd_panel_io_handle_t;
typedef void esp_lcd_panel_io_event_data_t;
typedef struct { unsigned signals; } semaphore_t;
typedef semaphore_t *SemaphoreHandle_t;
typedef struct { bool last; } lv_display_t;
typedef struct { int x1, y1, x2, y2; } lv_area_t;
typedef int lv_timer_t;
typedef struct { size_t total_size, free_size, free_biggest_size, max_used; } lv_mem_monitor_t;
static void lv_mem_monitor(lv_mem_monitor_t *m) { *m = (lv_mem_monitor_t){49152, 32768, 32768, 16384}; }
static size_t heap_caps_get_free_size(int caps) { (void)caps; return 20000; }
static size_t heap_caps_get_largest_free_block(int caps) { (void)caps; return 16000; }
typedef enum { LV_EVENT_REFR_START, LV_EVENT_REFR_READY } lv_event_code_t;
typedef struct { lv_event_code_t code; } lv_event_t;
static uint32_t host_us;
static unsigned submitted;
static bool fail_submit, complete_on_wait;
static lv_area_t host_area;
static uint8_t *host_pixels;
static void host_complete(void);
static int64_t esp_timer_get_time(void) { return host_us; }
static lv_event_code_t lv_event_get_code(lv_event_t *event) { return event->code; }
static unsigned lv_area_get_size(const lv_area_t *a) {
    return (unsigned)(a->x2 - a->x1 + 1) * (a->y2 - a->y1 + 1);
}
static bool lv_display_flush_is_last(lv_display_t *d) { return d->last; }
static void *st7789p3_panel_handle(void) { return (void *)1; }
static const char *esp_err_to_name(int err) { (void)err; return "error"; }
static bool xSemaphoreGive(SemaphoreHandle_t sem) {
    assert(sem->signals == 0); sem->signals = 1; return true;
}
static bool xSemaphoreGiveFromISR(SemaphoreHandle_t sem, BaseType_t *woken) {
    xSemaphoreGive(sem); *woken = pdTRUE; return true;
}
static bool xSemaphoreTake(SemaphoreHandle_t sem, uint32_t delay) {
    assert(delay == portMAX_DELAY);
    if (!sem->signals) {
        assert(complete_on_wait); complete_on_wait = false; host_complete();
    }
    assert(sem->signals == 1); sem->signals = 0; return true;
}
static int esp_lcd_panel_draw_bitmap(void *panel, int x1, int y1, int x2, int y2, void *px) {
    assert(panel == (void *)1);
    host_area = (lv_area_t){x1, y1, x2, y2}; host_pixels = px;
    ++submitted; return fail_submit ? -1 : 0;
}
"""

CHECKS = r"""
static void host_complete(void) {
    host_us += 1920;
    assert(graphics_color_done(NULL, NULL, NULL));
}
static void refresh_start(void) {
    lv_event_t event = {LV_EVENT_REFR_START}; graphics_refresh_event(&event);
}
int main(void) {
    semaphore_t sem = {0}; s_flush_done = &sem;
    lv_display_t display = {0}; uint8_t pixels[15360];
    refresh_start();
    for (unsigned block = 0; block < 16; ++block) {
        display.last = block == 15;
        lv_area_t area = {0, (int)block * 20, 239, (int)block * 20 + 19};
        graphics_flush(&display, &area, pixels);
        assert(host_area.x1 == 0 && host_area.x2 == 240);
        assert(host_area.y1 == (int)block * 20 && host_area.y2 == (int)(block + 1) * 20);
        assert(host_pixels == pixels && sem.signals == 0);
        if (block % 2 == 0) {
            host_complete(); assert(sem.signals == 1);
        } else complete_on_wait = true;
        graphics_flush_wait(&display); assert(!sem.signals);
    }
    assert(s_stats.chunks == 16 && s_stats.pixels == 76800);
    assert(s_stats.full_refreshes == 1 && s_stats.transfer_us == 16 * 1920);
    assert(s_stats.full_latency_us == 16 * 1920 && s_stats.intervals == 0);
    refresh_start();
    for (unsigned block = 0; block < 14; ++block) {
        display.last = block == 13;
        int end = block == 13 ? 320 : (int)(block + 1) * 24;
        lv_area_t area = {0, (int)block * 24, 239, end - 1};
        graphics_flush(&display, &area, pixels);
        assert(host_area.y1 == (int)block * 24 && host_area.y2 == end);
        complete_on_wait = true;
        graphics_flush_wait(&display);
    }
    assert(s_stats.full_refreshes == 2 && s_stats.chunks == 30 && s_stats.pixels == 153600);
    assert(s_stats.intervals == 1 && s_stats.interval_us == 14 * 1920);
    assert(s_stats.interval_min_us == 14 * 1920 && s_stats.interval_max_us == 14 * 1920);
    /* 横屏的 15360 字节缓冲容纳 24 行，每屏 10 块；末块仅 16 行。 */
    refresh_start();
    for (unsigned block = 0; block < 10; ++block) {
        display.last = block == 9;
        int end = block == 9 ? 240 : (int)(block + 1) * 24;
        lv_area_t area = {0, (int)block * 24, 319, end - 1};
        graphics_flush(&display, &area, pixels);
        assert(host_area.x2 == 320 && host_area.y2 == end);
        complete_on_wait = true; graphics_flush_wait(&display);
    }
    assert(s_stats.full_refreshes == 3 && s_stats.chunks == 40 && s_stats.pixels == 230400);
    assert(s_stats.intervals == 2 && s_stats.interval_us == (14 + 10) * 1920);
    /* 刷新周期可能先开始，上一周期末块的 DMA 随后才完成。 */
    refresh_start();
    s_stats.refresh_pixels = 240 * 300;
    display.last = true;
    lv_area_t last = {0, 300, 239, 319};
    graphics_flush(&display, &last, pixels);
    refresh_start(); host_complete(); graphics_flush_wait(&display);
    assert(s_stats.full_refreshes == 4);
    /* 局部刷新与失败提交都不能冒充整屏完成，失败不会遗留完成令牌。 */
    refresh_start();
    lv_area_t small = {8, 8, 51, 51};
    graphics_flush(&display, &small, pixels);
    host_complete(); graphics_flush_wait(&display);
    assert(s_stats.full_refreshes == 4);
    assert(s_stats.previous_full_us == 0);
    /* 绘制阶段与等待阶段分开；屏内空隙从上块完成到本块调用，包含绘制剩余部分。 */
    refresh_start(); display.last = false;
    uint32_t work_before = s_stats.stage_us, wait_before = s_stats.wait_us;
    host_us += 700;
    graphics_flush(&display, &small, pixels);
    host_complete(); host_us += 500;
    graphics_flush_wait(&display);
    graphics_flush(&display, &small, pixels);
    assert(s_stats.stage_us - work_before == 700 + 1920 + 500);
    assert(s_stats.wait_us == wait_before && s_stats.gap_us == 500);
    complete_on_wait = true; graphics_flush_wait(&display);
    assert(s_stats.wait_us - wait_before == 1920);
    fail_submit = true;
    graphics_flush(&display, &small, pixels);
    assert(s_stats.errors == 1 && sem.signals == 1 && s_stats.refresh_pixels == 0);
    graphics_flush_wait(&display); assert(sem.signals == 0);
    fail_submit = false;
    graphics_flush(&display, &small, pixels);
    complete_on_wait = true; graphics_flush_wait(&display);
    /* uint32_t 微秒计时回绕仍给出正确的短时差值。 */
    host_us = UINT32_MAX - 1000;
    graphics_flush(&display, &small, pixels);
    uint32_t previous = s_stats.transfer_us;
    host_complete(); graphics_flush_wait(&display);
    assert(s_stats.transfer_us - previous == 1920);
    host_us += 2000000; graphics_stats_log(NULL);
    assert(!s_stats.chunks && !s_stats.full_refreshes && !s_stats.errors);
    assert(submitted == 47);
    assert(atomic_load(&s_completed_transfers) == submitted - 1);
    assert(atomic_load(&s_transfer_errors) == 1);
    puts("PASS LCD callbacks: DMA before/after wait, portrait and landscape chunks with partial last block, exclusive coordinates, partial/full completion, previous-cycle final DMA, submit failure/recovery, no stale semaphore token, timer wrap");
}
"""


def main():
    # 直接编译生产文件中的回调段，板级初始化由目标 IDF 编译验证。
    source = (ROOT / "main/Impl/Desk_Companion_graphics_esp32.c").read_text(encoding="utf-8")
    callbacks = source.split("desk_companion_status_t graphics_esp32_init(", 1)[0]
    # 显示旋转由目标初始化验证；此测试只编译 DMA/刷新回调。
    callbacks = re.sub(r'static bool graphics_set_camera_landscape\(.*?\n}\n', '', callbacks, flags=re.DOTALL)
    callbacks = callbacks.replace('static lv_display_t *s_display;\n', '')
    callbacks = re.sub(r'^#include .*$', '', callbacks, flags=re.MULTILINE)
    env = os.environ.copy()
    env["PATH"] = str(Path(CC).parent) + os.pathsep + env["PATH"]
    with tempfile.TemporaryDirectory(prefix="desk-lcd-test-") as directory:
        path = Path(directory) / "callbacks.c"
        executable = Path(directory) / "callbacks.exe"
        path.write_text(STUBS + callbacks + CHECKS, encoding="utf-8")
        subprocess.run([CC, "-std=c11", "-O2", "-Wall", "-Wextra", str(path), "-o", str(executable)],
                       env=env, check=True)
        subprocess.run([str(executable)], env=env, check=True, timeout=10)


if __name__ == "__main__":
    main()
