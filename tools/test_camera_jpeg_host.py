"""运行真实 JPEG EOI 扫描函数，覆盖跨 DMA 边界与旧帧尾残留。"""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CC = Path('C:/msys64/ucrt64/bin/gcc.exe')
source = (ROOT / 'components/espressif__esp32-camera/driver/cam_hal.c').read_text(encoding='utf-8')
begin = source.index('static int cam_verify_jpeg_eoi(')
end = source.index('static bool cam_get_next_frame(', begin)
start_begin = end
start_end = source.index('void IRAM_ATTR ll_cam_send_event(', start_begin)
test = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#define JPEG_EOI_MARKER_LEN 2
static const uint8_t JPEG_EOI_BYTES[] = {0xff, 0xd9};
''' + source[begin:end] + r'''
int main(void) {
    uint8_t buffer[4096];
    // VSYNC 计数包含多余块；真正帧尾比最后节点早，最后节点还保留旧帧尾。
    for (unsigned offset = 500; offset < 3100; ++offset) {
        memset(buffer, 0xaa, sizeof(buffer));
        buffer[offset] = 0xff; buffer[offset+1] = 0xd9;
        buffer[3500] = 0xff; buffer[3501] = 0xd9;
        assert(cam_verify_jpeg_eoi(buffer, sizeof(buffer), true) == (int)offset);
        assert(cam_verify_jpeg_eoi(buffer, sizeof(buffer), false) == 3500);
    }
    memset(buffer, 0xff, sizeof(buffer));
    assert(cam_verify_jpeg_eoi(buffer, sizeof(buffer), true) == -1);
    buffer[1024] = 0xd9;
    assert(cam_verify_jpeg_eoi(buffer, sizeof(buffer), true) == 1023);
    assert(cam_verify_jpeg_eoi(buffer, 1, true) == -1);
    assert(cam_verify_jpeg_eoi(buffer, 0, true) == -1);
    puts("PASS JPEG EOI: 2600 offsets, stale frame tails, DMA boundary, missing/truncated markers");
}
'''
test += r'''
typedef struct { uint8_t *buf; struct { long tv_sec, tv_usec; } timestamp; } frame_t;
typedef struct { bool en; frame_t fb; } slot_t;
typedef struct { bool psram_mode, jpeg_mode; int frame_cnt; size_t fb_size, dma_half_buffer_size; slot_t frames[2]; } camera_t;
static camera_t camera;
static camera_t *cam_obj = &camera;
static unsigned sync_calls, starts;
#define ESP_CACHE_MSYNC_FLAG_DIR_C2M 1
#define ESP_CACHE_MSYNC_FLAG_INVALIDATE 2
static int esp_cache_msync(void *buffer, size_t size, unsigned flags) {
    assert((uintptr_t)buffer % 32 == 0);
    assert(size == 2048 && flags == 3);
    for (size_t i=0; i<size; ++i) assert(((uint8_t *)buffer)[i] == 0);
    ++sync_calls; return 0;
}
static bool ll_cam_start(camera_t *cam, int position) { (void)cam; (void)position; ++starts; return true; }
static void ll_cam_do_vsync(camera_t *cam) { (void)cam; }
static unsigned long long esp_timer_get_time(void) { return 1234567; }
''' + source[start_begin:start_end] + r'''
static void check_frame_reuse(void) {
    _Alignas(32) uint8_t buffers[2][2048];
    memset(buffers, 0xff, sizeof(buffers)); buffers[1][512] = 0xd9;
    camera.psram_mode = camera.jpeg_mode = true; camera.frame_cnt = 2;
    camera.fb_size = camera.dma_half_buffer_size = 1024;
    for (int i=0; i<2; ++i) camera.frames[i].fb.buf = buffers[i];
    camera.frames[0].en = false; camera.frames[1].en = true;
    int position = 0;
    assert(cam_start_frame(&position) && position == 1 && sync_calls == 1 && starts == 1);
    assert(buffers[0][512] == 0xff); // 借出的帧槽不能清零。
    assert(cam_verify_jpeg_eoi(buffers[1], 2048, true) == -1); // 旧 EOI 已清除。
    camera.frames[1].en = false;
    assert(!cam_start_frame(&position) && sync_calls == 1 && starts == 1);
    camera.frames[0].en = true; camera.jpeg_mode = false;
    assert(cam_start_frame(&position) && position == 0 && sync_calls == 1);
    assert(buffers[0][512] == 0xff); // RGB 预览保留原路径。
    puts("PASS JPEG frame reuse: borrowed slot protected, old EOI cleared, cache synchronized before DMA, RGB path preserved");
}
'''
test = test.replace('int main(void) {', 'static void check_frame_reuse(void);\nint main(void) {\n    check_frame_reuse();')
env = os.environ.copy()
env['PATH'] = str(CC.parent) + os.pathsep + env['PATH']
with tempfile.TemporaryDirectory(prefix='camera-jpeg-') as directory:
    path = Path(directory)
    (path / 'test.c').write_text(test, encoding='utf-8')
    subprocess.run([str(CC), '-std=c11', '-O2', str(path / 'test.c'), '-o', str(path / 'test.exe')], check=True, env=env)
    subprocess.run([str(path / 'test.exe')], check=True, env=env)

dma_source = (ROOT / 'components/espressif__esp32-camera/target/esp32s3/ll_cam.c').read_text(encoding='utf-8')
dma_begin = dma_source.index('bool ll_cam_dma_sizes(')
dma_end = dma_source.index('size_t IRAM_ATTR ll_cam_memcpy(', dma_begin)
dma_test = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
typedef struct {
    bool jpeg_mode, psram_mode;
    size_t dma_bytes_per_item, recv_size, dma_buffer_size, dma_half_buffer_size,
           dma_half_buffer_cnt, dma_node_buffer_size;
} cam_obj_t;
static unsigned rgb_calls;
static bool ll_cam_calc_rgb_dma(cam_obj_t *cam) { (void)cam; ++rgb_calls; return true; }
''' + dma_source[dma_begin:dma_end] + r'''
int main(void) {
    cam_obj_t cam = {.jpeg_mode=true, .recv_size=15360};
    assert(ll_cam_dma_sizes(&cam));
    assert(cam.dma_buffer_size <= CONFIG_CAMERA_JPEG_DMA_BUFFER_SIZE);
    assert(cam.dma_half_buffer_cnt >= 4);
    assert(cam.dma_buffer_size == cam.dma_half_buffer_cnt * cam.dma_half_buffer_size);
    assert(cam.dma_node_buffer_size == cam.dma_half_buffer_size);
    cam.psram_mode = true;
    assert(ll_cam_dma_sizes(&cam) && cam.dma_buffer_size == 15360 && cam.dma_half_buffer_size == 1024);
    cam.jpeg_mode = false;
    assert(ll_cam_dma_sizes(&cam) && rgb_calls == 1);
    puts("PASS JPEG DMA ring: internal memory bound, >=4 slots, PSRAM and RGB paths preserved");
}
'''
with tempfile.TemporaryDirectory(prefix='camera-jpeg-dma-') as directory:
    path = Path(directory)
    (path / 'test.c').write_text(dma_test, encoding='utf-8')
    for size in (2048, 4096, 8192, 16384):
        subprocess.run([str(CC), '-std=c11', '-O2', f'-DCONFIG_CAMERA_JPEG_DMA_BUFFER_SIZE={size}',
                        str(path / 'test.c'), '-o', str(path / 'test.exe')], check=True, env=env)
        subprocess.run([str(path / 'test.exe')], check=True, env=env)
