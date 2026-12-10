"""提取并编译实际 App 音频控制函数，验证握手后启用、相机切换及断线重连。

不模拟真实 FreeRTOS 并发、I2S、网络阻塞或传感器时序。
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def extract_function(source, name):
    marker = source.index(name + "(")
    start = source.rfind("\n", 0, marker) + 1
    brace = source.index("{", start)
    depth = 0
    for end in range(brace, len(source)):
        depth += (source[end] == "{") - (source[end] == "}")
        if depth == 0:
            return source[start:end + 1]
    raise ValueError(f"未找到 {name} 函数结尾")


PREFIX = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <setjmp.h>
#include "Desk_Companion_voice.h"
#include "desk_companion_camera_preview.h"
#include "desk_companion_device_state.h"
#define STARTUP_AUDIO_CONTROL (1u << 13)
#define STARTUP_AUDIO_CHANGED (1u << 12)
#define STARTUP_STOP_REQUESTED (1u << 2)
#define STARTUP_AUDIO_STOPPED (1u << 14)
#define STARTUP_AUDIO_QUIESCED (1u << 19)
#define pdFALSE 0
#define portMAX_DELAY UINT32_MAX
#define pdMS_TO_TICKS(ms) (ms)
#define CONFIG_DESK_COMPANION_XIAOZHI_RETRY_INTERVAL_MS 3000
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGI(...) ((void)0)
#define portENTER_CRITICAL(...) ((void)0)
#define portEXIT_CRITICAL(...) ((void)0)
static bool s_audio_enabled, s_voice_ready, s_audio_stopping, s_network_ready, s_audio_transport_ready;
static desk_device_fsm_t s_device;
static bool s_chat_connected, s_monitor_live, s_camera_ready;
static char s_qr_payload[160];
static bool s_receiving_tts, s_wake_interrupted;
static uint32_t s_tts_generation;
static void *s_events = (void *)1, *s_tts_mutex = (void *)2;
static unsigned bits, scenario, phase, starts, stops, acknowledgements;
static bool live, locked;
static jmp_buf finished;
static unsigned xEventGroupGetBits(void *g) { (void)g; return bits; }
static unsigned xEventGroupSetBits(void *g, unsigned value) { (void)g; bits |= value; return bits; }
static unsigned xEventGroupClearBits(void *g, unsigned value) {
    (void)g; unsigned previous = bits; bits &= ~value; return previous;
}
static unsigned xEventGroupWaitBits(void *g, unsigned value, int clear, int all, unsigned wait);
static void vTaskSuspend(void *task) {
    (void)task; assert(!live && !locked && !s_voice_ready && (bits & STARTUP_AUDIO_STOPPED));
    longjmp(finished, 1);
}
static void xSemaphoreTake(void *m, unsigned wait) { (void)m; (void)wait; assert(!locked); locked = true; }
static void xSemaphoreGive(void *m) { (void)m; assert(locked); locked = false; }
static void startup_voice_encoded(const uint8_t *data, size_t length) { (void)data; (void)length; }
static void startup_voice_event(desk_voice_event_t event, uint32_t generation) { (void)event; (void)generation; }
static void desk_companion_voice_memory_log(const char *label) { (void)label; }
void desk_camera_preview_audio_stopped(void) { assert(!live && !s_voice_ready); ++acknowledgements; }
void desk_companion_voice_set_mode(desk_voice_mode_t mode) { assert(locked && live && mode == DESK_VOICE_PAUSED); }
void desk_companion_voice_flush(void) { assert(locked && live && !s_voice_ready); }
desk_companion_status_t desk_companion_voice_start(desk_voice_encoded_callback_t encoded,
                                                  desk_voice_event_callback_t event);
desk_companion_status_t desk_companion_voice_stop(void) {
    assert(!locked && live && !s_voice_ready && !desk_device_fsm_conversation_active(&s_device) && !s_receiving_tts);
    ++stops;
    if ((scenario == 1 || scenario == 8) && stops == 1) return DESK_COMPANION_STATUS_TIMEOUT;
    live = false; return DESK_COMPANION_STATUS_OK;
}
'''

TEST = r'''
desk_companion_status_t desk_companion_voice_start(desk_voice_encoded_callback_t encoded,
                                                  desk_voice_event_callback_t event) {
    assert(!locked && !live && !s_voice_ready && encoded && event);
    assert(s_network_ready && s_audio_transport_ready); ++starts;
    if (scenario == 2 && starts == 1) return DESK_COMPANION_STATUS_NO_MEMORY;
    live = true;
    if (scenario == 3 && starts == 1) startup_camera_event(DESK_CAMERA_OPEN_REQUESTED);
    if (scenario == 5 && starts == 1) s_audio_transport_ready = false;
    if (scenario == 7 && starts == 1) assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_PROVISION_REQUEST));
    return DESK_COMPANION_STATUS_OK;
}
static unsigned xEventGroupWaitBits(void *g, unsigned value, int clear, int all, unsigned wait) {
    (void)g; (void)all; assert(!locked);
    switch (scenario) {
    case 0:
        switch (phase++) {
        case 0: assert(!live && !starts); s_network_ready = true; bits |= STARTUP_AUDIO_CONTROL; break;
        case 1:
            assert(!live && !starts && s_network_ready && !s_audio_transport_ready);
            s_audio_transport_ready = true; bits |= STARTUP_AUDIO_CONTROL; break;
        case 2:
            assert(live && s_voice_ready && starts == 1);
            startup_camera_event(DESK_CAMERA_OPEN_REQUESTED); break;
        case 3:
            assert(!live && acknowledgements == 1 && !s_audio_enabled);
            s_network_ready = s_audio_transport_ready = false; startup_camera_event(DESK_CAMERA_CLOSED); break;
        case 4:
            assert(!live && starts == 1 && s_audio_enabled && !s_network_ready);
            s_network_ready = true; bits |= STARTUP_AUDIO_CONTROL; break;
        case 5:
            assert(!live && starts == 1 && !s_audio_transport_ready);
            s_audio_transport_ready = true; bits |= STARTUP_AUDIO_CONTROL; break;
        case 6:
            assert(live && s_voice_ready && starts == 2);
            bits |= STARTUP_STOP_REQUESTED; break;
        default: assert(0);
        }
        break;
    case 1:
        switch (phase++) {
        case 0: assert(live); startup_camera_event(DESK_CAMERA_OPEN_REQUESTED); break;
        case 1:
            assert(stops == 1 && live && s_audio_stopping && !s_voice_ready && !acknowledgements);
            assert(wait == 1000); startup_camera_event(DESK_CAMERA_CLOSED); break;
        case 2:
            assert(stops == 2 && live && starts == 2 && s_voice_ready && !s_audio_stopping);
            bits |= STARTUP_STOP_REQUESTED; break;
        default: assert(0);
        }
        break;
    case 2:
        switch (phase++) {
        case 0:
            assert(!live && starts == 1 && wait == 3000);
            startup_camera_event(DESK_CAMERA_OPEN_REQUESTED); break;
        case 1: assert(!live && acknowledgements == 1); startup_camera_event(DESK_CAMERA_CLOSED); break;
        case 2: assert(live && starts == 2 && s_voice_ready); bits |= STARTUP_STOP_REQUESTED; break;
        default: assert(0);
        }
        break;
    case 3:
        assert(phase++ == 0 && !live && starts == 1 && stops == 1 && acknowledgements == 1);
        bits |= STARTUP_STOP_REQUESTED; break;
    case 4:
        switch (phase++) {
        case 0:
            assert(live && s_voice_ready);
            s_network_ready = s_audio_transport_ready = false; bits |= STARTUP_AUDIO_CONTROL; break;
        case 1:
            assert(!live && stops == 1 && starts == 1);
            s_network_ready = true; bits |= STARTUP_AUDIO_CONTROL; break;
        case 2:
            assert(!live && starts == 1);
            s_audio_transport_ready = true; bits |= STARTUP_AUDIO_CONTROL; break;
        case 3: assert(live && starts == 2 && s_voice_ready); bits |= STARTUP_STOP_REQUESTED; break;
        default: assert(0);
        }
        break;
    case 6:
    case 7:
    case 8:
        if (scenario == 7 && phase == 0) phase = 1;
        switch (phase++) {
        case 0:
            assert(live && s_voice_ready);
            assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_PROVISION_REQUEST)); bits |= STARTUP_AUDIO_CONTROL; break;
        case 1:
            if (scenario == 8) {
                assert(live && stops == 1 && !(bits & STARTUP_AUDIO_QUIESCED) && wait == 1000);
                --phase; scenario = 6; break;
            }
            assert(!live && !s_voice_ready && (bits & STARTUP_AUDIO_QUIESCED));
            assert(starts == 1 && !acknowledgements);
            assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_PROVISION_END)); s_audio_transport_ready = false;
            bits |= STARTUP_AUDIO_CONTROL; break;
        case 2:
            assert(!live && starts == 1);
            s_audio_transport_ready = true; bits |= STARTUP_AUDIO_CONTROL; break;
        case 3:
            assert(live && starts == 2 && s_voice_ready);
            bits |= STARTUP_STOP_REQUESTED; break;
        default: assert(0);
        }
        break;
    default:
        switch (phase++) {
        case 0:
            assert(!live && starts == 1 && stops == 1 && !s_voice_ready);
            s_audio_transport_ready = true; bits |= STARTUP_AUDIO_CONTROL; break;
        case 1: assert(live && starts == 2 && s_voice_ready); bits |= STARTUP_STOP_REQUESTED; break;
        default: assert(0);
        }
        break;
    }
    unsigned result = bits;
    if (clear) bits &= ~value;
    return result;
}
int main(void) {
    for (unsigned iteration = 0; iteration < 90; ++iteration) {
        scenario = iteration % 9;
        phase = starts = stops = acknowledgements = bits = 0;
        live = locked = s_voice_ready = s_audio_stopping = false;
        desk_device_fsm_init(&s_device);
        desk_device_context_t context = {0};
        assert(desk_device_fsm_dispatch(&s_device, DESK_DEVICE_EVENT_START, &context));
        s_chat_connected = s_camera_ready = true; s_monitor_live = false; s_qr_payload[0] = 0;
        s_receiving_tts = s_wake_interrupted = false;
        s_network_ready = s_audio_transport_ready = scenario != 0; s_audio_enabled = true;
        if (!setjmp(finished)) startup_audio_task(NULL);
        bool enabled = s_audio_enabled;
        startup_camera_event(DESK_CAMERA_CLOSED);
        assert(s_audio_enabled == enabled); /* 关闭服务后不重新唤醒音频。 */
    }
    puts("PASS audio control: 90 cycles, TLS/hello gate, camera handoff, reconnect, stop retries, startup races, reprovision quiescence + timeout, shutdown");
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=shutil.which("gcc"))
    args = parser.parse_args()
    if not args.cc:
        parser.error("需要主机 GCC，使用 --cc 指定路径")
    app = (ROOT / "main/App/Desk_Companion_xiaozhi_app.c").read_text(encoding="utf-8")
    source = PREFIX + "\n".join(extract_function(app, name) for name in
                               ("startup_state_context_locked", "startup_state_is_locked",
                                "startup_state_dispatch_locked", "startup_camera_event")) + "\n"
    source += extract_function(app, "startup_audio_task") + TEST
    env = os.environ.copy()
    env["PATH"] = str(Path(args.cc).resolve().parent) + os.pathsep + env["PATH"]
    with tempfile.TemporaryDirectory(prefix="desk-audio-control-") as directory:
        path = Path(directory) / "audio_control.c"
        path.write_text(source, encoding="utf-8")
        executable = Path(directory) / ("audio_control.exe" if os.name == "nt" else "audio_control")
        subprocess.run([args.cc, "-std=c11", "-O2", "-I", str(ROOT / "main/App"),
                        "-I", str(ROOT / "main/Impl"), "-I", str(ROOT / "main/Middleware"),
                        str(path), str(ROOT / "main/App/desk_companion_device_state.c"), "-o", str(executable)], env=env, check=True)
        subprocess.run([str(executable)], env=env, check=True, timeout=10)


if __name__ == "__main__":
    main()
