"""编译实际 OV3660 BSP，检查快速时钟取帧失败后的重建、帧归还和关闭。

仅检查生命周期，不模拟传感器、DMA 或实机帧率。
"""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CC = "C:/msys64/ucrt64/bin/gcc.exe"

HEADERS = {
    "esp_log.h": r"""
#pragma once
#include <assert.h>
#include <stdarg.h>
#include <string.h>
static unsigned benchmark_results;
static unsigned benchmark_payload, benchmark_invalid;
static void benchmark_log(const char *format, ...) {
    if (strstr(format, "Capture-only payload:") != NULL) {
        va_list args; va_start(args, format);
        benchmark_payload = va_arg(args, unsigned);
        (void)va_arg(args, unsigned);
        benchmark_invalid = va_arg(args, unsigned);
        va_end(args);
        return;
    }
    if (strstr(format, "Capture-only result:") == NULL) return;
    va_list args; va_start(args, format);
    unsigned frames = va_arg(args, unsigned), elapsed = va_arg(args, unsigned);
    unsigned wall = va_arg(args, unsigned), wall_decimal = va_arg(args, unsigned);
    unsigned stamp = va_arg(args, unsigned), stamp_decimal = va_arg(args, unsigned);
    unsigned wait = va_arg(args, unsigned);
    va_end(args);
    assert(frames == 11 && elapsed == 1000);
    assert(wall == 10 && wall_decimal == 0 && stamp == 10 && stamp_decimal == 0 && wait == 100);
    ++benchmark_results;
}
#define ESP_LOGI(tag, ...) benchmark_log(__VA_ARGS__)
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
""",
    "freertos/FreeRTOS.h": "#pragma once\n#include <stdint.h>\ntypedef unsigned TickType_t;\n#define portTICK_PERIOD_MS 1\n#define pdMS_TO_TICKS(ms) (ms)\n",
    "freertos/task.h": "#pragma once\n#include \"FreeRTOS.h\"\nstatic TickType_t ticks;\nstatic TickType_t xTaskGetTickCount(void) { return ticks; }\nstatic void vTaskDelay(TickType_t delay) { ticks += delay; }\n",
    "esp_timer.h": "#pragma once\n#include <stdint.h>\n#include \"freertos/task.h\"\nstatic int64_t esp_timer_get_time(void) { return (int64_t)ticks * 1000; }\n",
    "esp_camera.h": r"""
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_CAMERA_NOT_DETECTED 1
#define OV3660_PID 0x3660
#define LEDC_TIMER_0 0
#define LEDC_CHANNEL_0 0
#define PIXFORMAT_RGB565 1
#define PIXFORMAT_JPEG 2
#define FRAMESIZE_QVGA 1
#define FRAMESIZE_240X320 2
#define CAMERA_FB_IN_PSRAM 1
#define CAMERA_GRAB_LATEST 1
typedef struct {
    int pin_pwdn, pin_reset, pin_xclk, pin_sccb_sda, pin_sccb_scl, sccb_i2c_port;
    int pin_d7, pin_d6, pin_d5, pin_d4, pin_d3, pin_d2, pin_d1, pin_d0;
    int pin_vsync, pin_href, pin_pclk, xclk_freq_hz, ledc_timer, ledc_channel;
    int pixel_format, frame_size, jpeg_quality, fb_count, fb_location, grab_mode;
} camera_config_t;
typedef struct { uint8_t *buf; size_t len, width, height; struct { long tv_sec, tv_usec; } timestamp; } camera_fb_t;
typedef struct sensor_s sensor_t;
struct sensor_s {
    struct { unsigned PID; } id;
    struct { int framesize; } status;
    int pixformat;
    int (*get_reg)(sensor_t *, int, int);
    int (*set_reg)(sensor_t *, int, int, int);
    int (*set_pll)(sensor_t *, int, int, int, int, int, int, int, int);
    int (*set_special_effect)(sensor_t *, int);
    int (*set_whitebal)(sensor_t *, int);
    int (*set_wb_mode)(sensor_t *, int);
    int (*set_saturation)(sensor_t *, int);
    int (*set_exposure_ctrl)(sensor_t *, int);
    int (*set_gain_ctrl)(sensor_t *, int);
    int (*set_vflip)(sensor_t *, int);
};
esp_err_t esp_camera_init(const camera_config_t *);
esp_err_t esp_camera_deinit(void);
sensor_t *esp_camera_sensor_get(void);
bool esp_camera_get_psram_mode(void);
esp_err_t esp_camera_set_psram_mode(bool);
camera_fb_t *esp_camera_fb_get(void);
void esp_camera_fb_return(camera_fb_t *);
static const char *esp_err_to_name(esp_err_t err) { (void)err; return "fake"; }
""",
}

TEST = r"""
#include <assert.h>
#include <stdio.h>
#include "main/Impl/Desk_Companion_ov3660.c"
static bool live, borrowed, powered_down;
static bool monitor_sensor;
static bool psram_dma = true;
static unsigned inits, deinits, captures, returns, pll_calls, register_reads, register_writes;
static bool fail_first_get, fail_reinit, fail_pll, fail_register_read, fail_register_write;
static int banding_values[4];
static uint8_t pixels[320 * 240 * 2];
static camera_fb_t fb = {.buf=pixels, .len=sizeof(pixels), .width=240, .height=320};
static int image_option(sensor_t *s, int value) { (void)s; (void)value; return 0; }
static int register_read(sensor_t *s, int address, int mask) {
    (void)s; assert(mask == 0xffff || mask == 0xff || mask == 0xffffff || mask == 0x3ff || mask == 0x3f);
    ++register_reads;
    if (fail_register_read) return -1;
    if (address == 0x3808) return monitor_sensor ? 320 : 240;
    if (address == 0x380a) return monitor_sensor ? 240 : 320;
    if (address == 0x380c) return 2300;
    if (address == 0x380e) return 783;
    const int addresses[] = {0x3a08, 0x3a0a, 0x3a0e, 0x3a0d};
    for (unsigned i = 0; i < 4; ++i) if (address == addresses[i]) return banding_values[i];
    return 0;
}
static int register_write(sensor_t *s, int address, int mask, int value) {
    (void)s;
    const int addresses[] = {0x3a08, 0x3a0a, 0x3a0e, 0x3a0d};
    const int masks[] = {0x3ff, 0x3ff, 0x3f, 0x3f};
#if CONFIG_DESK_COMPANION_CAMERA_CLOCK_25
    const int expected[] = {109, 91, 7, 8};
#elif CONFIG_DESK_COMPANION_CAMERA_CLOCK_30
    const int expected[] = {130, 109, 6, 7};
#elif CONFIG_DESK_COMPANION_CAMERA_CLOCK_35
    const int expected[] = {152, 127, 5, 6};
#elif CONFIG_DESK_COMPANION_CAMERA_CLOCK_36_25
    const int expected[] = {158, 131, 4, 5};
#elif CONFIG_DESK_COMPANION_CAMERA_CLOCK_37_5
    const int expected[] = {163, 136, 4, 5};
#else
    const int expected[] = {174, 145, 4, 5};
#endif
    unsigned index = register_writes++ % 4;
    assert(address == addresses[index] && mask == masks[index] && value == expected[index]);
    if (fail_register_write) return -1;
    banding_values[index] = value;
    return 0;
}
static int pll_option(sensor_t *s, int bypass, int mul, int sys, int root,
                      int pre, int seld5, int manual, int divider) {
    (void)s; ++pll_calls;
    assert(mul <= 31 && sys <= 15 && pre <= 3 && divider <= 31 && seld5 <= 3);
    assert(root == 0);
    const int pre2[] = {2, 3, 4, 6}, seld2[] = {2, 2, 4, 5};
    unsigned vco = 20000000u * mul * (root ? 2 : 1) * 2 / pre2[pre];
    unsigned pll = bypass ? 20000000u : vco * 2 / sys / seld2[seld5];
#if CONFIG_DESK_COMPANION_CAMERA_CLOCK_25
    const unsigned expected_sysclk = 25000000;
    assert(pre == 2 && 20000000u * 2 / pre2[pre] == 10000000);
#elif CONFIG_DESK_COMPANION_CAMERA_CLOCK_30
    const unsigned expected_sysclk = 30000000;
    assert(pre == 2 && 20000000u * 2 / pre2[pre] == 10000000);
#elif CONFIG_DESK_COMPANION_CAMERA_CLOCK_35
    const unsigned expected_sysclk = 35000000;
    assert(pre == 2 && 20000000u * 2 / pre2[pre] == 10000000);
#elif CONFIG_DESK_COMPANION_CAMERA_CLOCK_36_25
    const unsigned expected_sysclk = 36250000;
    assert(pre == 2 && 20000000u * 2 / pre2[pre] == 10000000);
#elif CONFIG_DESK_COMPANION_CAMERA_CLOCK_37_5
    const unsigned expected_sysclk = 37500000;
    assert(pre == 2 && 20000000u * 2 / pre2[pre] == 10000000);
#else
    const unsigned expected_sysclk = 40000000;
    assert(pre == 2 && 20000000u * 2 / pre2[pre] == 10000000);
#endif
    assert(vco >= 150000000 && vco <= 500000000);
#if CONFIG_DESK_COMPANION_CAMERA_PCLK_16
    const unsigned expected_pclk = 16000000;
#else
    const unsigned expected_pclk = expected_sysclk / 2;
#endif
    assert(pll / 4 == expected_sysclk && pll / 2 / (manual ? divider : 1) == expected_pclk);
    return fail_pll ? -1 : 0;
}
static sensor_t sensor = {.id={OV3660_PID}, .status={FRAMESIZE_240X320}, .pixformat=PIXFORMAT_RGB565,
    .get_reg=register_read, .set_reg=register_write, .set_pll=pll_option,
    .set_special_effect=image_option, .set_whitebal=image_option, .set_wb_mode=image_option,
    .set_saturation=image_option, .set_exposure_ctrl=image_option,
    .set_gain_ctrl=image_option, .set_vflip=image_option};
desk_companion_status_t pca9557_board_set(pca9557_board_pin_t pin, bool high) {
    if (pin == PCA9557_CAMERA_PWDN) powered_down = high;
    return DESK_COMPANION_STATUS_OK;
}
esp_err_t esp_camera_init(const camera_config_t *config) {
    assert(!live && !borrowed && !powered_down); ++inits;
    monitor_sensor = config->pixel_format == PIXFORMAT_JPEG;
    sensor.status.framesize = monitor_sensor ? FRAMESIZE_QVGA : FRAMESIZE_240X320;
    sensor.pixformat = config->pixel_format;
    assert(config->fb_count == 3 && config->fb_location == CAMERA_FB_IN_PSRAM);
    assert(config->grab_mode == CAMERA_GRAB_LATEST);
    assert(config->frame_size == (monitor_sensor ? FRAMESIZE_QVGA : FRAMESIZE_240X320));
    if (monitor_sensor) assert(config->jpeg_quality == 20 && !psram_dma);
    fb.width = monitor_sensor ? 320 : 240;
    fb.height = monitor_sensor ? 240 : 320;
    fb.len = monitor_sensor ? 32 : sizeof(pixels);
    pixels[0] = 0xff; pixels[1] = 0xd8;
    pixels[30] = 0xff; pixels[31] = 0xd9;
    if (fail_reinit && inits == 2) return -1;
    live = true; return ESP_OK;
}
esp_err_t esp_camera_deinit(void) {
    assert(live && !borrowed); ++deinits; live = false; return ESP_OK;
}
sensor_t *esp_camera_sensor_get(void) { assert(live); return &sensor; }
bool esp_camera_get_psram_mode(void) { return psram_dma; }
esp_err_t esp_camera_set_psram_mode(bool enable) { psram_dma = enable; return ESP_OK; }
camera_fb_t *esp_camera_fb_get(void) {
    assert(live && !borrowed); ++captures;
    ticks += 100; fb.timestamp.tv_sec = ticks / 1000; fb.timestamp.tv_usec = (ticks % 1000) * 1000;
    if (fail_first_get && captures == 1) return NULL;
    borrowed = true; return &fb;
}
void esp_camera_fb_return(camera_fb_t *frame) {
    assert(frame == &fb && borrowed); ++returns; borrowed = false;
}
static void reset(void) {
    ov3660_deinit(); assert(!live && !borrowed);
    inits = deinits = captures = returns = pll_calls = register_reads = register_writes = 0;
    fail_first_get = fail_reinit = fail_pll = fail_register_read = fail_register_write = false;
}
static bool cancel_benchmark(void) { assert(!borrowed); return captures < 5; }
int main(void) {
    ov3660_frame_t frame = {0};
    assert(ov3660_capture(&frame) == DESK_COMPANION_STATUS_INVALID_STATE);
    assert(ov3660_measure_capture(1000, NULL) == DESK_COMPANION_STATUS_INVALID_STATE);
    assert(ov3660_init() == DESK_COMPANION_STATUS_OK);
    assert(ov3660_capture(NULL) == DESK_COMPANION_STATUS_INVALID_ARGUMENT);
    assert(ov3660_capture(&frame) == DESK_COMPANION_STATUS_OK);
    assert(frame.width == 240 && frame.height == 320 && frame.length == sizeof(pixels));
    ov3660_release_frame(&frame); ov3660_release_frame(&frame);
    assert(returns == 1 && !frame.private_handle);
    reset();
    assert(ov3660_init() == DESK_COMPANION_STATUS_OK);
    assert(ov3660_measure_capture(0, NULL) == DESK_COMPANION_STATUS_INVALID_ARGUMENT);
    assert(ov3660_measure_capture(60001, NULL) == DESK_COMPANION_STATUS_INVALID_ARGUMENT);
    assert(ov3660_measure_capture(1000, NULL) == DESK_COMPANION_STATUS_OK);
    assert(benchmark_results == 1 && register_reads == 54 + 6 * CONFIG_DESK_COMPANION_CAMERA_FAST_RGB565);
    assert(register_writes == 4 * CONFIG_DESK_COMPANION_CAMERA_FAST_RGB565 && captures == returns && !borrowed);
    reset();
    assert(ov3660_init() == DESK_COMPANION_STATUS_OK);
    assert(ov3660_measure_capture(1000, cancel_benchmark) == DESK_COMPANION_STATUS_INVALID_STATE);
    assert(captures == 5 && returns == 5 && live && !borrowed && benchmark_results == 1);
    reset();
    fail_first_get = true;
    assert(ov3660_init() == DESK_COMPANION_STATUS_OK);
#if CONFIG_DESK_COMPANION_CAMERA_FAST_RGB565
    assert(ov3660_capture(&frame) == DESK_COMPANION_STATUS_OK);
    assert(inits == 2 && deinits == 1 && pll_calls == 1 && !s_fast_clock_active);
    assert(register_writes == 4 && s_sysclk_hz == 20000000 && s_pclk_hz == 10000000);
    ov3660_release_frame(&frame);
    assert(ov3660_capture(&frame) == DESK_COMPANION_STATUS_OK && inits == 2);
    ov3660_release_frame(&frame);
    reset();
    fail_first_get = fail_reinit = true;
    assert(ov3660_init() == DESK_COMPANION_STATUS_OK);
    assert(ov3660_capture(&frame) == DESK_COMPANION_STATUS_IO);
    assert(!live && !s_initialized && powered_down && !borrowed);
    reset();
    fail_pll = true;
    assert(ov3660_init() == DESK_COMPANION_STATUS_IO);
    assert(deinits == 1 && !live && powered_down);
    reset();
    fail_register_read = true;
    assert(ov3660_init() == DESK_COMPANION_STATUS_IO);
    assert(deinits == 1 && !live && powered_down && !register_writes);
    reset();
    fail_register_write = true;
    assert(ov3660_init() == DESK_COMPANION_STATUS_IO);
    assert(deinits == 1 && !live && powered_down && register_writes == 1);
#else
    assert(ov3660_capture(&frame) == DESK_COMPANION_STATUS_TIMEOUT);
    assert(inits == 1 && !pll_calls);
#endif
    reset();
    assert(ov3660_init() == DESK_COMPANION_STATUS_OK);
    assert(pll_calls == CONFIG_DESK_COMPANION_CAMERA_FAST_RGB565);
    reset();
    psram_dma = true;
    assert(ov3660_init_monitor() == DESK_COMPANION_STATUS_OK);
    assert(monitor_sensor && !s_fast_clock_active && pll_calls == 0);
    assert(register_writes == 0);
    assert(ov3660_measure_capture(1000, NULL) == DESK_COMPANION_STATUS_OK);
    assert(benchmark_payload == 32 && benchmark_invalid == 0 && captures == returns && !borrowed);
    assert(s_sysclk_hz == 50000000 && s_pclk_hz == 10000000);
    reset();
    assert(ov3660_init_monitor() == DESK_COMPANION_STATUS_OK);
    pixels[31] = 0; // 缺失 JPEG EOI 必须计为无效帧，但仍归还全部帧。
    assert(ov3660_measure_capture(1000, NULL) == DESK_COMPANION_STATUS_OK);
    assert(benchmark_invalid == 11 && captures == returns && !borrowed);
    reset();
    assert(ov3660_init_monitor() == DESK_COMPANION_STATUS_OK);
    fb.len = 3; // 截断帧不能访问帧尾越界。
    assert(ov3660_measure_capture(1000, NULL) == DESK_COMPANION_STATUS_OK);
    assert(benchmark_payload == 3 && benchmark_invalid == 11 && captures == returns && !borrowed);
    reset();
    assert(ov3660_init_monitor() == DESK_COMPANION_STATUS_OK);
    assert(ov3660_measure_capture(1000, cancel_benchmark) == DESK_COMPANION_STATUS_INVALID_STATE);
    assert(captures == 5 && returns == 5 && !borrowed);
    reset();
    puts("PASS camera BSP: PLL/banding, cleanup, frame return, fallback, close/reopen; RGB/JPEG diagnostic arithmetic, valid/truncated/missing-EOI frames and cancellation; hardware timing not simulated");
}
"""


def main():
    env = os.environ.copy()
    env["PATH"] = str(Path(CC).parent) + os.pathsep + env["PATH"]
    with tempfile.TemporaryDirectory(prefix="desk-camera-bsp-") as directory:
        work = Path(directory)
        headers = dict(HEADERS)
        source = (ROOT / "main/Impl/Desk_Companion_ov3660.c").read_text(encoding="utf-8")
        import re
        pins = sorted(set(re.findall(r"\bBOARD_\w+", source)))
        headers["Desk_Companion_board_pins.h"] = "\n".join(f"#define {name} 0" for name in pins)
        for name, content in headers.items():
            path = work / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content, encoding="utf-8")
        (work / "test.c").write_text(TEST, encoding="utf-8")
        for clock, pclk16 in [(25, 0), (30, 0), (35, 0), ("36_25", 0),
                              ("37_5", 0), (40, 0), (40, 1), (0, 0)]:
            fast = int(clock != 0)
            (work / "sdkconfig.h").write_text(
                f"#define CONFIG_DESK_COMPANION_CAMERA_FAST_RGB565 {fast}\n"
                + f"#define CONFIG_DESK_COMPANION_CAMERA_PCLK_16 {pclk16}\n"
                + "".join(f"#define CONFIG_DESK_COMPANION_CAMERA_CLOCK_{mhz} {int(clock == mhz)}\n"
                          for mhz in [25, 30, 35, "36_25", "37_5", 40]))
            executable = work / f"test-{clock}-{pclk16}.exe"
            subprocess.run([CC, "-std=c11", "-O2", "-I", str(work), "-I", str(ROOT),
                            "-I", str(ROOT / "main/Impl"), str(work / "test.c"),
                            "-o", str(executable)], env=env, check=True)
            subprocess.run([str(executable)], env=env, check=True, timeout=10)


if __name__ == "__main__":
    main()
