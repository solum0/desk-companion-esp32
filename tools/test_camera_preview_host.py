"""编译实际相机预览源码，验证像素转换、退出取帧、重试与缓冲生命周期。

用法：python tools/test_camera_preview_host.py --cc C:/msys64/ucrt64/bin/gcc.exe
不模拟真实传感器时序、LCD DMA、并发调度或实机 FPS。
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from test_voice_host import STUBS as VOICE_STUBS

ROOT = Path(__file__).resolve().parents[1]
STUBS = dict(VOICE_STUBS)
STUBS["sdkconfig.h"] += "\n#define CONFIG_CAMERA_CORE1 1\n"
STUBS.update({
    "src/misc/cache/instance/lv_image_cache.h": "#pragma once\n#include \"lvgl.h\"\nstatic inline void lv_image_cache_drop(const void *source) { (void)source; assert(host_locked); }\n",
    "esp_timer.h": "#pragma once\n#include <stdint.h>\n#include \"freertos/FreeRTOS.h\"\nstatic inline int64_t esp_timer_get_time(void) { return (int64_t)host_ticks * 1000; }\n",
    "esp_log.h": "#pragma once\n#define ESP_LOGI(tag,...) ((void)(tag))\n#define ESP_LOGW(tag,...) ((void)(tag))\n#define ESP_LOGE(tag,...) ((void)(tag))\n",
    "freertos/task.h": r"""
#pragma once
#include "FreeRTOS.h"
typedef void *TaskHandle_t;
#define tskNO_AFFINITY (-1)
#define pdPASS 1
static void (*host_entry)(void *);
static void host_suspend(void);
static inline TickType_t xTaskGetTickCount(void) { return host_ticks; }
static inline int xTaskCreate(void (*entry)(void *), const char *name, unsigned stack,
                              void *arg, unsigned priority, void **handle) {
    (void)name; (void)stack; (void)arg; (void)priority;
    host_entry = entry; *handle = (void *)1; return pdPASS;
}
static inline int xTaskCreatePinnedToCore(void (*entry)(void *), const char *name, unsigned stack,
                                         void *arg, unsigned priority, void **handle, BaseType_t core) {
    assert(core == 1);
    return xTaskCreate(entry, name, stack, arg, priority, handle);
}
static inline void vTaskSuspend(void *task) { (void)task; host_suspend(); }
static inline void vTaskDelete(void *task) { (void)task; }
""",
    "freertos/event_groups.h": r"""
#pragma once
#include "FreeRTOS.h"
typedef void *EventGroupHandle_t;
typedef unsigned EventBits_t;
static unsigned host_bits;
static void host_wait(TickType_t wait);
static inline void *xEventGroupCreate(void) { host_bits = 0; return (void *)1; }
static inline void vEventGroupDelete(void *g) { (void)g; }
static inline unsigned xEventGroupSetBits(void *g, unsigned bits) {
    (void)g; host_bits |= bits; return host_bits;
}
static inline unsigned xEventGroupGetBits(void *g) { (void)g; return host_bits; }
static inline unsigned xEventGroupClearBits(void *g, unsigned bits) {
    (void)g; unsigned previous = host_bits; host_bits &= ~bits; return previous;
}
static inline unsigned xEventGroupWaitBits(void *g, unsigned bits, int clear, int all, unsigned wait) {
    (void)g; (void)all;
    if (!(host_bits & bits) || bits == 1) host_wait(wait);
    unsigned result = host_bits;
    if (clear) host_bits &= ~bits;
    return result;
}
""",
    "lvgl.h": r"""
#pragma once
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
typedef struct { int unused; } lv_event_t;
typedef struct lv_obj_t {
    struct lv_obj_t *parent;
    unsigned flags;
    int deleted;
    int width, height, align, x, y, bg_opa;
    void (*clicked)(lv_event_t *);
    char text[128];
} lv_obj_t;
typedef struct {
    struct { unsigned magic, cf, w, h, stride; } header;
    unsigned data_size;
    const uint8_t *data;
} lv_image_dsc_t;
#define LV_IMAGE_HEADER_MAGIC 0x19
#define LV_COLOR_FORMAT_RGB565 1
#define LV_OBJ_FLAG_HIDDEN 1
#define LV_OBJ_FLAG_SCROLLABLE 2
#define LV_EVENT_CLICKED 1
#define LV_ALIGN_TOP_LEFT 0
#define LV_ALIGN_TOP_RIGHT 1
#define LV_ALIGN_TOP_MID 2
#define LV_ALIGN_BOTTOM_MID 3
#define LV_ALIGN_BOTTOM_RIGHT 4
#define LV_ALIGN_CENTER 5
#define LV_OPA_COVER 255
#define LV_OPA_50 127
#define LV_TEXT_ALIGN_CENTER 0
#define LV_LABEL_LONG_DOT 0
#define LV_SYMBOL_LEFT "<"
#define LV_SYMBOL_RIGHT ">"
#define LV_SYMBOL_REFRESH "R"
static bool host_locked;
static lv_obj_t host_objects[4096];
static unsigned host_object_count;
static unsigned host_published;
static lv_obj_t host_status_screen;
static lv_obj_t *host_active_screen = &host_status_screen;
static inline lv_obj_t *lv_screen_active(void) { assert(host_locked); return host_active_screen; }
static inline void lv_screen_load(lv_obj_t *screen) {
    assert(host_locked && screen && !screen->deleted); host_active_screen = screen;
}
static const lv_image_dsc_t *host_source;
static inline lv_obj_t *lv_layer_top(void) { return NULL; }
static inline lv_obj_t *lv_obj_create(lv_obj_t *parent) {
    assert(host_locked && host_object_count < 4096);
    lv_obj_t *object = &host_objects[host_object_count++];
    memset(object, 0, sizeof(*object)); object->parent = parent; return object;
}
#define lv_label_create lv_obj_create
#define lv_button_create lv_obj_create
#define lv_image_create lv_obj_create
static inline void lv_obj_delete(lv_obj_t *object) {
    assert(host_locked && !object->deleted);
    for (unsigned i = 0; i < host_object_count; ++i)
        if (!host_objects[i].deleted && host_objects[i].parent == object) lv_obj_delete(&host_objects[i]);
    object->deleted = 1;
}
static inline void lv_label_set_text(lv_obj_t *object, const char *text) {
    assert(host_locked && !object->deleted); snprintf(object->text, sizeof(object->text), "%s", text);
}
static inline void lv_label_set_text_fmt(lv_obj_t *object, const char *format, ...) {
    va_list args; va_start(args, format); assert(host_locked && !object->deleted);
    vsnprintf(object->text, sizeof(object->text), format, args); va_end(args);
}
static inline void lv_obj_add_flag(lv_obj_t *object, unsigned flag) {
    assert(host_locked && !object->deleted); object->flags |= flag;
}
static inline void lv_obj_remove_flag(lv_obj_t *object, unsigned flag) {
    assert(host_locked && !object->deleted); object->flags &= ~flag;
}
static inline void lv_image_set_src(lv_obj_t *object, const lv_image_dsc_t *source) {
    assert(host_locked && !object->deleted && source->data);
    assert(source->header.w == 320 && source->header.h == 240 && source->header.stride == 640);
    assert(source->data_size == 240 * 320 * 2);
    host_source = source; ++host_published;
}
static inline void lv_obj_invalidate(lv_obj_t *object) { assert(host_locked && !object->deleted); }
static inline void lv_obj_set_size(lv_obj_t *object, int width, int height) {
    assert(host_locked && !object->deleted); object->width = width; object->height = height;
}
static inline void lv_obj_set_width(lv_obj_t *object, int width) {
    assert(host_locked && !object->deleted); object->width = width;
}
#define lv_label_set_long_mode(...) ((void)0)
static inline void lv_obj_align(lv_obj_t *object, int align, int x, int y) {
    assert(host_locked && !object->deleted); object->align = align; object->x = x; object->y = y;
}
static inline void lv_obj_center(lv_obj_t *object) { lv_obj_align(object, LV_ALIGN_CENTER, 0, 0); }
static inline void lv_obj_add_event_cb(lv_obj_t *object, void (*clicked)(lv_event_t *), int event, void *data) {
    (void)event; (void)data; assert(host_locked && !object->deleted); object->clicked = clicked;
}
#define lv_obj_set_style_pad_all(...) ((void)0)
#define lv_obj_set_style_border_width(...) ((void)0)
#define lv_obj_set_style_radius(...) ((void)0)
#define lv_obj_set_style_shadow_width(...) ((void)0)
#define lv_obj_set_style_bg_color(...) ((void)0)
static inline void lv_obj_set_style_bg_opa(lv_obj_t *object, int opacity, int selector) {
    (void)selector; assert(host_locked && !object->deleted); object->bg_opa = opacity;
}
#define lv_obj_set_style_text_color(...) ((void)0)
#define lv_obj_set_style_text_align(...) ((void)0)
""",
})

PIXELS_TEST = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "main/App/desk_companion_camera_image.c"
static uint8_t input[DESK_CAMERA_SOURCE_WIDTH * DESK_CAMERA_SOURCE_HEIGHT * 2];
static uint8_t guarded[DESK_CAMERA_IMAGE_BYTES + 16];
int main(void) {
    memset(guarded, 0xa5, sizeof(guarded));
    const uint16_t colors[] = {0xf800, 0x07e0, 0x001f, 0xffff};
    for (unsigned y = 0; y < 320; ++y)
        for (unsigned x = 0; x < 240; ++x) {
            uint16_t color = colors[x / 60];
            input[(y * 240 + x) * 2] = color >> 8;
            input[(y * 240 + x) * 2 + 1] = color;
        }
    uint8_t *output = guarded + 8;
    assert(desk_camera_image_convert(input, sizeof(input), 240, 320, output));
    for (unsigned y = 0; y < 240; ++y)
        for (unsigned x = 0; x < 320; ++x) {
            uint16_t color = colors[y / 60];
            assert(output[(y * 320 + x) * 2] == (color & 255));
            assert(output[(y * 320 + x) * 2 + 1] == (color >> 8));
        }
    /* 不对称坐标编码检查转向、四角和全部 76800 个源像素。 */
    for (unsigned i = 0; i < 240 * 320; ++i) {
        input[i * 2] = i >> 8; input[i * 2 + 1] = i;
    }
    assert(desk_camera_image_convert(input, sizeof(input), 240, 320, output));
    for (unsigned y = 0; y < 240; ++y)
        for (unsigned x = 0; x < 320; ++x) {
            unsigned source_index = (319 - x) * 240 + y;
            unsigned output_index = y * 320 + x;
            assert(output[output_index * 2] == (source_index & 255));
            assert(output[output_index * 2 + 1] == ((source_index >> 8) & 255));
        }
    assert(output[0] == ((319 * 240) & 255));
    assert(output[(320 - 1) * 2] == 0);
    assert(output[(239 * 320) * 2] == ((319 * 240 + 239) & 255));
    assert(output[(240 * 320 - 1) * 2] == (239 & 255));
    assert(!desk_camera_image_convert(NULL, sizeof(input), 240, 320, output));
    assert(!desk_camera_image_convert(input, sizeof(input), 240, 320, NULL));
    assert(!desk_camera_image_convert(input, sizeof(input) - 1, 240, 320, output));
    assert(!desk_camera_image_convert(input, sizeof(input), 320, 240, output));
    assert(!desk_camera_image_convert(input, sizeof(input), 0, 320, output));
    for (unsigned i = 0; i < 8; ++i) {
        assert(guarded[i] == 0xa5); assert(guarded[sizeof(guarded) - 1 - i] == 0xa5);
    }
    /* 非对齐输入和输出也逐像素校验，并保留两侧哨兵。 */
    static uint8_t unaligned_input[sizeof(input) + 1];
    memcpy(unaligned_input + 1, input, sizeof(input));
    memset(guarded, 0xa5, sizeof(guarded));
    output = guarded + 9;
    assert(desk_camera_image_convert(unaligned_input + 1, sizeof(input), 240, 320, output));
    for (unsigned y = 0; y < 240; ++y)
        for (unsigned x = 0; x < 320; ++x) {
            unsigned source_index = (319 - x) * 240 + y;
            unsigned output_index = y * 320 + x;
            assert(output[output_index * 2] == (source_index & 255));
            assert(output[output_index * 2 + 1] == ((source_index >> 8) & 255));
        }
    for (unsigned i = 0; i < 9; ++i) assert(guarded[i] == 0xa5);
    for (unsigned i = 9 + DESK_CAMERA_IMAGE_BYTES; i < sizeof(guarded); ++i)
        assert(guarded[i] == 0xa5);
    puts("PASS camera pixels: 240x320 full-frame clockwise rotation, RGB color bars, endian conversion, every sample, unaligned buffers, bounds, invalid frames");
}
"""

LIFECYCLE_TEST = r"""
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include "main/App/desk_companion_camera_preview.c"
#include "main/App/desk_companion_camera_image.c"
static jmp_buf stopped;
static unsigned scenario, phase, init_count, deinit_count, capture_count, release_count;
static bool camera_live, borrowed, audio_on = true;
static bool landscape;
static unsigned open_events, close_events;
static const uint8_t *first_pixels;
static lv_obj_t *close_button;
static uint8_t frame_data[320 * 240 * 2];
static bool lock_graphics(uint32_t timeout) {
    (void)timeout; assert(!host_locked); host_locked = true; return true;
}
static void unlock_graphics(void) { assert(host_locked); host_locked = false; }
static bool set_camera_landscape(bool enabled) {
    assert(host_locked); landscape = enabled; return true;
}
static void camera_event(desk_camera_event_t event) {
    assert(host_locked);
    if (event == DESK_CAMERA_OPEN_REQUESTED) {
        ++open_events; audio_on = false;
        if (scenario != 3) desk_camera_preview_audio_stopped();
    } else {
        assert(event == DESK_CAMERA_CLOSED && !camera_live && !borrowed && !s_image_descriptor.data);
        ++close_events; audio_on = true;
    }
}
static void open_ui(void) {
    lock_graphics(0); desk_camera_preview_open();
    assert(landscape && s_panel->width == 320 && s_panel->height == 240);
    assert(s_panel->parent == NULL && host_active_screen == s_panel);
    assert(s_previous_screen == &host_status_screen);
    assert(s_image->parent == s_panel && s_image->width == 320 && s_image->height == 240);
    assert(s_image->align == LV_ALIGN_TOP_LEFT && !s_image->x && !s_image->y);
    close_button = NULL;
    for (unsigned i = 0; i < host_object_count; ++i) {
        lv_obj_t *object = &host_objects[i];
        if (object->deleted || object->parent != s_panel || !object->clicked) continue;
        /* 控件位于图像之后，且在画面边角半透明悬浮，不占独立栏位。 */
        assert(object > s_image);
        if (object->clicked == camera_close_clicked) {
            close_button = object;
            assert(object->width == 44 && object->height == 44 && object->bg_opa == LV_OPA_50);
            assert(object->align == LV_ALIGN_TOP_RIGHT && object->x == -8 && object->y == 8);
        } else assert(object->clicked == camera_retry_clicked); /* 没有音频开关。 */
    }
    assert(close_button);
    bool back_symbol = false;
    for (unsigned i = 0; i < host_object_count; ++i)
        if (!host_objects[i].deleted && host_objects[i].parent == close_button &&
            !strcmp(host_objects[i].text, LV_SYMBOL_RIGHT)) back_symbol = true;
    assert(back_symbol);
    assert(!audio_on);
    unlock_graphics();
}
static void close_ui(void) {
    lock_graphics(0); close_button->clicked(NULL);
    assert(s_panel->flags & LV_OBJ_FLAG_HIDDEN);
    assert(host_active_screen == &host_status_screen && !landscape); unlock_graphics();
}
static void retry_ui(void) { lock_graphics(0); camera_retry_clicked(NULL); unlock_graphics(); }
static void request_stop(void) {
    atomic_store(&s_stop_requested, true); atomic_store(&s_open_requested, false);
    xEventGroupSetBits(s_events, CAMERA_CHANGED);
}
desk_companion_status_t ov3660_init(void) {
    assert(!host_locked && !camera_live && !audio_on);
    assert(host_bits & CAMERA_AUDIO_STOPPED); ++init_count;
    if (scenario == 1 && init_count == 1) return DESK_COMPANION_STATUS_NOT_FOUND;
    if (scenario == 4) close_ui(); /* 初始化期间返回，不再额外等待首帧。 */
    camera_live = true; return DESK_COMPANION_STATUS_OK;
}
void ov3660_deinit(void) {
    assert(!host_locked && camera_live && !borrowed);
    ++deinit_count; camera_live = false;
}
desk_companion_status_t ov3660_capture(ov3660_frame_t *frame) {
    assert(!host_locked && camera_live && !borrowed); ++capture_count;
    if (scenario == 0 && phase == 3) close_ui(); /* 返回发生在阻塞取帧期间。 */
    if (scenario == 2 && capture_count <= 3) return DESK_COMPANION_STATUS_TIMEOUT;
    borrowed = true;
    *frame = (ov3660_frame_t){.data = frame_data, .width = 240, .height = 320,
                             .length = scenario == 1 && capture_count == 1 ? 1 : sizeof(frame_data),
                             .private_handle = (void *)1};
    return DESK_COMPANION_STATUS_OK;
}
void ov3660_release_frame(ov3660_frame_t *frame) {
    assert(!host_locked && borrowed && frame->private_handle);
    ++release_count; borrowed = false; *frame = (ov3660_frame_t){0};
}
static void host_suspend(void) {
    assert(!host_locked && !camera_live && !borrowed && !s_panel && !s_image_descriptor.data);
    assert(host_active_screen == &host_status_screen && !s_previous_screen && !landscape);
    longjmp(stopped, 1);
}
static void host_wait(TickType_t wait) {
    host_ticks += wait == portMAX_DELAY ? 100 : wait;
    if (phase == 0) {
        assert(init_count == 0); open_ui(); ++phase; return;
    }
    if (scenario == 0) {
        switch (phase++) {
        case 1:
            assert(host_published == 1 && release_count == 1);
            assert(s_status_label->flags & LV_OBJ_FLAG_HIDDEN); close_ui(); break;
        case 2: assert(!s_panel && deinit_count == 1 && audio_on && close_events == 1); open_ui(); break;
        case 3: assert(host_published == 1 && release_count == 2); break;
        case 4: assert(!s_panel && deinit_count == 2 && audio_on && close_events == 2); request_stop(); break;
        default: assert(0);
        }
    } else if (scenario == 1) {
        switch (phase++) {
        case 1:
            assert(init_count == 1 && capture_count == 0);
            assert(!(s_retry_button->flags & LV_OBJ_FLAG_HIDDEN));
            assert(!(s_status_label->flags & LV_OBJ_FLAG_HIDDEN));
            assert(!audio_on);
            retry_ui(); break;
        case 2:
            assert(init_count == 2 && release_count == 1 && host_published == 0);
            assert(!(s_retry_button->flags & LV_OBJ_FLAG_HIDDEN)); retry_ui(); break;
        case 3:
            assert(init_count == 3 && deinit_count == 1 && release_count == 2 && host_published == 1);
            assert(s_retry_button->flags & LV_OBJ_FLAG_HIDDEN); request_stop(); break;
        default: assert(0);
        }
    } else if (scenario == 2) {
        switch (phase++) {
        case 1: case 2: assert(s_retry_button->flags & LV_OBJ_FLAG_HIDDEN); break;
        case 3:
            assert(capture_count == 3 && !host_published && !borrowed);
            assert(!(s_retry_button->flags & LV_OBJ_FLAG_HIDDEN)); retry_ui(); break;
        case 4:
            assert(init_count == 2 && deinit_count == 1 && release_count == 1 && host_published == 1);
            request_stop(); break;
        default: assert(0);
        }
    } else if (scenario == 3) {
        switch (phase++) {
        case 1:
            assert(wait == portMAX_DELAY && init_count == 0 && !host_published);
            assert(!audio_on && open_events == 1);
            /* 重复打开不重复回调，只有停止完成事件才能启动摄像头。 */
            open_ui(); assert(open_events == 1);
            desk_camera_preview_audio_stopped(); break;
        case 2:
            assert(init_count == 1 && host_published == 1);
            first_pixels = host_source->data; break;
        case 3:
            assert(host_published == 2 && host_source->data != first_pixels);
            assert(wait == 1); close_ui(); break;
        case 4: assert(!s_panel && audio_on && close_events == 1); request_stop(); break;
        default: assert(0);
        }
    } else {
        assert(phase++ == 1 && init_count == 1 && deinit_count == 1 && !capture_count);
        assert(!s_panel && audio_on && close_events == 1); request_stop();
    }
}
int main(void) {
    graphics_port_t graphics = {.lock = lock_graphics, .unlock = unlock_graphics,
                                .set_camera_landscape = set_camera_landscape};
    assert(desk_camera_preview_start(NULL, camera_event) == DESK_COMPANION_STATUS_INVALID_ARGUMENT);
    assert(desk_camera_preview_start(&graphics, NULL) == DESK_COMPANION_STATUS_INVALID_ARGUMENT);
    for (unsigned iteration = 0; iteration < 50; ++iteration) {
        scenario = iteration % 5;
        audio_on = true;
        phase = init_count = deinit_count = capture_count = release_count = host_published = open_events = close_events = 0;
        assert(desk_camera_preview_start(&graphics, camera_event) == DESK_COMPANION_STATUS_OK);
        assert(desk_camera_preview_start(&graphics, camera_event) == DESK_COMPANION_STATUS_INVALID_STATE);
        if (!setjmp(stopped)) host_entry(NULL);
        assert(desk_camera_preview_stop() == DESK_COMPANION_STATUS_OK);
        assert(!s_task && !s_events);
        assert(desk_camera_preview_stop() == DESK_COMPANION_STATUS_OK);
    }
    puts("PASS camera lifecycle: fullscreen/floating back only, 50 cycles, audio stop acknowledgement, idempotent open callback, restore after release, double buffer swap, close during init/capture, no stale publish, frame return, init/capture/format retry, cleanup");
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=shutil.which("gcc"))
    args = parser.parse_args()
    if not args.cc:
        parser.error("需要主机 GCC，使用 --cc 指定路径")
    env = os.environ.copy()
    env["PATH"] = str(Path(args.cc).resolve().parent) + os.pathsep + env["PATH"]
    with tempfile.TemporaryDirectory(prefix="desk-camera-test-") as directory:
        work = Path(directory)
        for name, source in STUBS.items():
            path = work / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(source, encoding="utf-8")
        for name, source in [("pixels", PIXELS_TEST), ("lifecycle", LIFECYCLE_TEST)]:
            path = work / f"{name}.c"
            path.write_text(source, encoding="utf-8")
            executable = work / (name + (".exe" if os.name == "nt" else ""))
            command = [args.cc, "-std=c11", "-O2", "-I", str(work), "-I", str(ROOT),
                       "-I", str(ROOT / "main/App"), "-I", str(ROOT / "main/Impl"),
                       str(path), "-o", str(executable)]
            subprocess.run(command, env=env, check=True)
            subprocess.run([str(executable)], env=env, check=True, timeout=10)


if __name__ == "__main__":
    main()
