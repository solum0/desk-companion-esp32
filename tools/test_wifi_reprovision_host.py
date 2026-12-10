"""编译实际 App/网络函数，验证三连击准入与配网交接；不模拟真实并发和 BLE。"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def extract_function(source, name):
    match = re.search(r"^(?:static )?\w+ " + re.escape(name) + r"\([^;]*?\)\s*\{", source, re.M)
    start = match.start()
    brace = source.index("{", start)
    depth = 0
    for end in range(brace, len(source)):
        depth += (source[end] == "{") - (source[end] == "}")
        if depth == 0:
            return source[start:end + 1] + "\n"
    raise ValueError(name)


APP_PREFIX = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "Desk_Companion_xiaozhi_app.h"
#include "Desk_Companion_voice.h"
#define STARTUP_REPROVISION_REQUESTED (1u << 18)
#define STARTUP_AUDIO_QUIESCED (1u << 19)
#define STARTUP_AUDIO_CONTROL (1u << 13)
#define STARTUP_STOP_REQUESTED (1u << 2)
#define STARTUP_VOICE_WAKE (1u << 4)
#define STARTUP_VOICE_DRAINED (1u << 5)
#define STARTUP_VOICE_ERROR (1u << 6)
#define STARTUP_RING_STOP (1u << 8)
#define STARTUP_MONITOR_ERROR (1u << 17)
#define STARTUP_WIFI_CLICK_WINDOW_MS 1500
#define LV_SYMBOL_WIFI "wifi"
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define pdMS_TO_TICKS(ms) (ms)
#define pdFALSE 0
#define portMAX_DELAY UINT32_MAX
#define portENTER_CRITICAL(...) ((void)0)
#define portEXIT_CRITICAL(...) ((void)0)
typedef unsigned EventBits_t;
typedef unsigned esp_xiaozhi_chat_handle_t;
typedef struct { char text[16]; } lv_obj_t;
typedef struct { lv_obj_t *label; } lv_event_t;
static bool s_audio_enabled, s_audio_stopping, s_receiving_tts, s_reprovision_requested, s_audio_transport_ready;
static bool s_voice_ready, s_network_ready, s_chat_connected, s_camera_ready, s_monitor_live, s_wake_interrupted;
static uint32_t s_tts_generation, s_drained_generation;
static unsigned mode_calls, flush_calls;
static desk_voice_mode_t last_mode;
static desk_device_fsm_t s_device;
static bool startup_state_is_locked(desk_device_state_t state);
static bool startup_state_dispatch_locked(desk_device_event_t event);
static uint8_t s_wifi_click_count;
static uint32_t s_wifi_click_started, now;
static char s_qr_payload[160];
static void *s_events, *s_tts_mutex;
static desk_companion_reprovision_callback_t s_reprovision;
static unsigned bits, waits, releases, callbacks, messages, wait_result;
static bool locked;
static desk_companion_status_t callback_status;
static unsigned xEventGroupGetBits(void *g) { (void)g; return bits; }
static unsigned xEventGroupSetBits(void *g, unsigned value) { (void)g; return bits |= value; }
static unsigned xEventGroupClearBits(void *g, unsigned value) {
    (void)g; unsigned result = bits; bits &= ~value; return result;
}
static unsigned xEventGroupWaitBits(void *g, unsigned value, int clear, int all, unsigned wait) {
    (void)g; assert(!clear && !all && wait == 20000 && !locked);
    assert(value == (STARTUP_AUDIO_QUIESCED | STARTUP_STOP_REQUESTED));
    assert(startup_state_is_locked(DESK_DEVICE_PROVISIONING) && releases == 1); ++waits; return wait_result;
}
static void xSemaphoreTake(void *m, unsigned wait) {
    (void)m; (void)wait; assert(!locked); locked = true;
}
static void xSemaphoreGive(void *m) { (void)m; assert(locked); locked = false; }
static uint32_t lv_tick_get(void) { return now; }
static void *lv_event_get_user_data(lv_event_t *event) { return event->label; }
static void lv_label_set_text(lv_obj_t *label, const char *text) { strcpy(label->text, text); }
static void startup_show_status(const char *message, const char *qr) {
    (void)message; (void)qr; assert(!locked); ++messages;
}
static void startup_chat_release(esp_xiaozhi_chat_handle_t *handle) {
    assert(startup_state_is_locked(DESK_DEVICE_PROVISIONING) && !s_audio_transport_ready && !locked);
    ++releases; *handle = 0;
}
void desk_companion_voice_set_mode(desk_voice_mode_t mode) { assert(locked); ++mode_calls; last_mode = mode; }
void desk_companion_voice_flush(void) { assert(locked); ++flush_calls; }
static desk_companion_status_t host_reprovision(void) {
    assert(!locked && releases == 1 && waits == 1 && startup_state_is_locked(DESK_DEVICE_PROVISIONING));
    assert(wait_result == STARTUP_AUDIO_QUIESCED); ++callbacks; return callback_status;
}
'''

APP_TEST = r'''

static lv_obj_t label;
static lv_event_t event = {&label};
static void reset(void) {
    s_audio_enabled = s_audio_transport_ready = s_voice_ready = s_network_ready = s_chat_connected = s_camera_ready = true;
    s_audio_stopping = s_receiving_tts = s_monitor_live = s_reprovision_requested = false;
    s_wifi_click_count = 0; s_wifi_click_started = now = 0;
    s_qr_payload[0] = 0; bits = waits = releases = callbacks = messages = 0;
    locked = s_wake_interrupted = false; mode_calls = flush_calls = 0; wait_result = STARTUP_AUDIO_QUIESCED;
    callback_status = DESK_COMPANION_STATUS_OK; s_reprovision = host_reprovision;
    desk_device_fsm_init(&s_device); assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_START));
}
static void click(uint32_t tick) { now = tick; startup_wifi_clicked(&event); }
static void triple(void) { click(100); click(500); click(900); }
static void make_busy(unsigned state) {
    switch (state) {
    case 0: s_audio_stopping = true; break;
    case 1: assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_WAKE)); break;
    case 2:
    case 3:
        assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_WAKE));
        assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_LISTEN));
        if (state == 3) assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_TTS_START));
        break;
    case 4: assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_RING_START)); break;
    case 5: assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_PREVIEW_OPEN)); s_audio_enabled = false; break;
    case 6:
    case 7:
    case 8:
        assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_MONITOR_START));
        if (state >= 7) assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_MONITOR_READY));
        if (state == 8) assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_MONITOR_STOP));
        break;
    }
}
int main(void) {
    reset(); click(100); click(800);
    assert(!bits && !s_reprovision_requested);
    click(1600); assert(bits & STARTUP_REPROVISION_REQUESTED);
    bits = 0; triple(); assert(!bits);
    reset(); click(100); click(800); click(1601); assert(!bits && s_wifi_click_count == 1);
    click(2000); click(2400); assert(bits & STARTUP_REPROVISION_REQUESTED);
    reset(); click(UINT32_MAX - 500); click(UINT32_MAX - 100); click(100);
    assert(bits & STARTUP_REPROVISION_REQUESTED);
    for (unsigned i = 0; i < 9; ++i) {
        reset(); make_busy(i); triple();
        assert(!bits && !s_reprovision_requested && !s_wifi_click_count && !strcmp(label.text, "Busy"));
        s_audio_enabled = true; s_audio_stopping = false;
        desk_device_fsm_init(&s_device); assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_START));
        click(1000); click(1200); assert(!bits);
        click(1400); assert(bits & STARTUP_REPROVISION_REQUESTED);
    }
    reset(); assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_PROVISION_REQUEST)); triple(); assert(!bits);
    reset(); strcpy(s_qr_payload, "existing provisioning"); triple(); assert(!bits);
    reset(); s_reprovision = NULL; triple(); assert(!bits);
    reset(); bits = STARTUP_STOP_REQUESTED; triple(); assert(bits == STARTUP_STOP_REQUESTED);
    for (unsigned i = 0; i < 9; ++i) {
        reset(); triple(); make_busy(i);
        esp_xiaozhi_chat_handle_t handle = 42;
        assert(!startup_reprovision(&handle));
        assert(handle == 42 && !s_reprovision_requested && !startup_state_is_locked(DESK_DEVICE_PROVISIONING) && !releases && !callbacks);
    }
    reset(); triple(); esp_xiaozhi_chat_handle_t handle = 42;
    assert(startup_reprovision(&handle));
    assert(!handle && callbacks == 1 && startup_state_is_locked(DESK_DEVICE_PROVISIONING) && !s_reprovision_requested);
    reset(); handle = 0; s_network_ready = s_chat_connected = s_voice_ready = s_audio_transport_ready = false;
    assert(startup_reprovision(&handle)); assert(callbacks == 1);
    reset(); handle = 42; wait_result = 0;
    assert(startup_reprovision(&handle)); assert(!callbacks && !startup_state_is_locked(DESK_DEVICE_PROVISIONING));
    reset(); handle = 42; wait_result |= STARTUP_STOP_REQUESTED;
    assert(startup_reprovision(&handle)); assert(!callbacks && !startup_state_is_locked(DESK_DEVICE_PROVISIONING));
    reset(); handle = 42; callback_status = DESK_COMPANION_STATUS_NO_MEMORY;
    assert(startup_reprovision(&handle)); assert(callbacks == 1 && !startup_state_is_locked(DESK_DEVICE_PROVISIONING));
    reset();
    assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_WAKE));
    assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_LISTEN));
    xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
    startup_protocol_voice_mode(DESK_VOICE_WAKE_STANDBY); assert(!mode_calls);
    startup_protocol_voice_mode(DESK_VOICE_LISTENING); assert(mode_calls == 1 && last_mode == DESK_VOICE_LISTENING);
    assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_TTS_START));
    startup_protocol_voice_mode(DESK_VOICE_WAKE_STANDBY); assert(mode_calls == 1);
    startup_protocol_voice_mode(DESK_VOICE_SPEAKING); assert(mode_calls == 2 && last_mode == DESK_VOICE_SPEAKING);
    xSemaphoreGive(s_tts_mutex);
    s_receiving_tts = true; startup_voice_event(DESK_VOICE_WAKE_DETECTED, 0);
    assert(startup_state_is_locked(DESK_DEVICE_WAKING) && s_wake_interrupted && !s_receiving_tts && flush_calls == 1);
    assert(bits & STARTUP_VOICE_WAKE);
    reset(); assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_PROVISION_REQUEST));
    startup_voice_event(DESK_VOICE_WAKE_DETECTED, 0); assert(!flush_calls && !bits);
    reset(); assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_MONITOR_START));
    startup_voice_event(DESK_VOICE_WAKE_DETECTED, 0); assert(!flush_calls && !bits);
    reset(); assert(startup_state_dispatch_locked(DESK_DEVICE_EVENT_RING_START));
    startup_voice_event(DESK_VOICE_WAKE_DETECTED, 0);
    assert(startup_state_is_locked(DESK_DEVICE_RINGING) && desk_device_fsm_wake_pending(&s_device) && !s_wake_interrupted);
    assert(flush_calls == 1 && (bits & STARTUP_RING_STOP));
    puts("PASS App FSM arbitration: busy monitor reply preserves listening/speaking, wake interrupt, provisioning/monitor wake rejection, ring wake handoff");
    puts("PASS Wi-Fi App: triple click/window/wrap, FSM busy admission, duplicates, admission recheck, offline setup, release before BLE, timeout/shutdown/failure");
}
'''

NETWORK_PREFIX = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdatomic.h>
#include "Desk_Companion_network.h"
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_LOGE(...) ((void)0)
#define portMAX_DELAY UINT32_MAX
static bool s_initialized, s_manager_initialized, s_credentials_backup_pending;
static atomic_bool s_running, s_provisioning, s_connecting, s_ip_ready;
static void *s_connect_mutex;
static bool locked;
static unsigned backup_calls, prepare_calls, start_calls, restore_calls, ready_calls, deinit_calls, failure;
static void xSemaphoreTake(void *m, unsigned wait) { (void)m; (void)wait; assert(!locked); locked = true; }
static void xSemaphoreGive(void *m) { (void)m; assert(locked); locked = false; }
static void network_delete_fallback_task(void) { assert(locked && atomic_load(&s_provisioning)); }
static esp_err_t network_backup_credentials(bool replace) {
    assert(locked && !replace && atomic_load(&s_provisioning)); ++backup_calls;
    if (failure == 1) return -1;
    s_credentials_backup_pending = true; return ESP_OK;
}
static esp_err_t network_prepare_provisioning_manager(void) {
    assert(backup_calls && locked); ++prepare_calls;
    if (failure == 2) return -1;
    s_manager_initialized = true; return ESP_OK;
}
static void network_notify(bool ready, const char *qr) {
    assert(locked && !qr); if (ready) ++ready_calls;
}
static void network_log_memory(const char *stage) { (void)stage; }
static esp_err_t network_start_provisioning(void) {
    assert(locked && s_credentials_backup_pending && s_manager_initialized);
    assert(!atomic_load(&s_ip_ready) && atomic_load(&s_provisioning)); ++start_calls;
    return failure == 3 ? -1 : ESP_OK;
}
static void wifi_prov_mgr_deinit(void) { assert(locked); ++deinit_calls; }
static esp_err_t network_restore_credentials_backup(void) {
    assert(locked && s_credentials_backup_pending); ++restore_calls;
    s_credentials_backup_pending = false; return ESP_OK;
}
static desk_companion_status_t core_status_from_esp(esp_err_t error) {
    return error == ESP_OK ? DESK_COMPANION_STATUS_OK : DESK_COMPANION_STATUS_FAILURE;
}
'''

NETWORK_TEST = r'''
static void reset(void) {
    s_initialized = true; s_connect_mutex = (void *)1;
    s_manager_initialized = s_credentials_backup_pending = locked = false;
    atomic_store(&s_running, true); atomic_store(&s_provisioning, false);
    atomic_store(&s_connecting, true); atomic_store(&s_ip_ready, true);
    backup_calls = prepare_calls = start_calls = restore_calls = ready_calls = deinit_calls = failure = 0;
}
int main(void) {
    reset(); assert(desk_companion_network_reprovision() == DESK_COMPANION_STATUS_OK);
    assert(start_calls == 1 && s_credentials_backup_pending && !locked && atomic_load(&s_provisioning));
    assert(!atomic_load(&s_connecting));
    assert(desk_companion_network_reprovision() == DESK_COMPANION_STATUS_INVALID_STATE);
    assert(start_calls == 1 && !locked);
    for (unsigned i = 1; i <= 3; ++i) {
        reset(); failure = i;
        assert(desk_companion_network_reprovision() == DESK_COMPANION_STATUS_FAILURE);
        assert(!locked && !atomic_load(&s_provisioning));
        assert(restore_calls == (i == 3)); assert(ready_calls == (i != 3));
        assert(deinit_calls == (i == 3));
    }
    reset(); s_initialized = false;
    assert(desk_companion_network_reprovision() == DESK_COMPANION_STATUS_INVALID_STATE);
    reset(); atomic_store(&s_running, false);
    assert(desk_companion_network_reprovision() == DESK_COMPANION_STATUS_INVALID_STATE && !locked);
    puts("PASS Wi-Fi network: backup before BLE, reconnect gate, duplicates, lifecycle checks, startup rollback");
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=shutil.which("gcc"))
    args = parser.parse_args()
    if not args.cc:
        parser.error("需要主机 GCC，使用 --cc 指定路径")
    app = (ROOT / "main/App/Desk_Companion_xiaozhi_app.c").read_text(encoding="utf-8")
    network = (ROOT / "main/Impl/Desk_Companion_network_esp32.c").read_text(encoding="utf-8")
    cases = {
        "app": APP_PREFIX + "".join(extract_function(app, name) for name in
                                   ("startup_state_context_locked", "startup_state_is_locked", "startup_state_can_locked",
                                    "startup_state_dispatch_locked", "startup_protocol_voice_mode", "startup_voice_event",
                                    "startup_wifi_clicked", "startup_reprovision")) + APP_TEST,
        "network": NETWORK_PREFIX + extract_function(network, "desk_companion_network_reprovision") + NETWORK_TEST,
    }
    env = os.environ.copy()
    env["PATH"] = str(Path(args.cc).resolve().parent) + os.pathsep + env["PATH"]
    with tempfile.TemporaryDirectory(prefix="desk-wifi-reprovision-") as directory:
        for name, source in cases.items():
            path = Path(directory) / f"{name}.c"
            path.write_text(source, encoding="utf-8")
            executable = path.with_suffix(".exe" if os.name == "nt" else "")
            subprocess.run([args.cc, "-std=c11", "-O2", "-I", str(ROOT / "main/App"),
                            "-I", str(ROOT / "main/Impl"), "-I", str(ROOT / "main/Middleware"), str(path), str(ROOT / "main/App/desk_companion_device_state.c"), "-o", str(executable)], env=env, check=True)
            subprocess.run([str(executable)], env=env, check=True, timeout=10)


if __name__ == "__main__":
    main()
