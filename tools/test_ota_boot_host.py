"""编译真实启动及 OTA 验证函数，检查 ACK 灯效准入与语音后独占自检顺序。"""
import os
from pathlib import Path
import subprocess
import tempfile
from test_audio_control_host import extract_function

ROOT = Path(__file__).resolve().parents[1]
PREFIX = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "Desk_Companion_status.h"
typedef struct { int unused; } graphics_port_t;
typedef void *esp_xiaozhi_chat_handle_t;
typedef unsigned EventBits_t;
static const char *TAG="test";
#define ESP_LOGI(tag,...) ((void)(tag))
#define ESP_LOGW(tag,...) ((void)(tag))
#define ESP_LOGE(tag,...) ((void)(tag))
#define portMAX_DELAY 999
#define pdFALSE 0
#define pdMS_TO_TICKS(x) (x)
#define STARTUP_AUDIO_QUIESCED 1
#define STARTUP_STOP_REQUESTED 2
#define STARTUP_AUDIO_CONTROL 4
#define STARTUP_CHAT_CHANGED 8
#define DESK_DEVICE_EVENT_OTA_BEGIN 1
#define DESK_DEVICE_EVENT_OTA_END 2
#define xSemaphoreTake(a,b) ((void)(a),(void)(b))
#define xSemaphoreGive(a) ((void)(a))
#define portENTER_CRITICAL(a) ((void)(a))
#define portEXIT_CRITICAL(a) ((void)(a))
static int s_events,s_tts_mutex,s_network_lock;
static graphics_port_t s_graphics;
static bool s_ota_validation_pending,s_voice_ready,s_network_ready,s_audio_transport_ready;
static bool pending_image,busy,updating,voice_was_started;
static unsigned quiesced=1,checks,confirms;
static int check_status,confirm_status;
static int sensor_status,light_status,breathing_status,app_status,network_status;
static unsigned probes,breathing_starts,light_cleanups;
static bool board_ready;
static char trace[128];
static void step(const char *text) { strcat(trace,text); }
static int desk_companion_network_init(void) { return 0; }
static int desk_companion_network_stop(void) { return 0; }
static int desk_ota_boot_init(void) { return 0; }
static bool desk_ota_boot_pending(void) { return pending_image; }
static int desk_companion_xiaozhi_identity_init(void) { return 0; }
static int board_i2c_init(void) { return 0; }
static int pca9557_board_init(void) { board_ready=true;return 0; }
static int ws2812b_init(void) { step("L");return light_status; }
static int qmi8658a_probe(void)
{ assert(board_ready);probes++;step("P");return sensor_status; }
static int ws2812b_start_breathing(void)
{ assert(!sensor_status && !light_status);breathing_starts++;step("H");return breathing_status; }
static void ws2812b_deinit(void) { light_cleanups++;step("D"); }
static int graphics_esp32_init(graphics_port_t *g) { (void)g;return 0; }
static int desk_companion_network_reprovision(void) { return 0; }
static void desk_companion_xiaozhi_app_network_changed(bool ready,const char *qr,void *ctx)
{ (void)ready;(void)qr;(void)ctx; }
static int desk_companion_xiaozhi_app_start(graphics_port_t *g,int (*fn)(void))
{ (void)g;(void)fn;step("A");return app_status; }
static int desk_companion_xiaozhi_app_stop(void) { return 0; }
static int desk_companion_network_start(void (*fn)(bool,const char *,void *),void *ctx)
{ (void)fn;(void)ctx;step("W");return network_status; }
static int desk_ota_boot_complete(bool healthy,const char *reason)
{ (void)reason;confirms++;step(healthy?"V":"F");return confirm_status; }
static bool startup_state_dispatch_locked(int event)
{ if(event==1) { if(busy)return false;updating=true;step("B"); }
  else { updating=false;step("E"); } return true; }
static void xEventGroupClearBits(int group,int bits) { (void)group;(void)bits; }
static void xEventGroupSetBits(int group,int bits) { (void)group;(void)bits; }
static unsigned xEventGroupWaitBits(int group,int bits,int clear,int all,int timeout)
{ (void)group;(void)bits;(void)clear;(void)all;(void)timeout;step("Q");return quiesced; }
static void startup_chat_release(void **handle) { *handle=NULL;step("C"); }
static int desk_self_test_boot(graphics_port_t *g)
{ (void)g;assert(voice_was_started && updating);checks++;step("S");return check_status; }
static const char *desk_self_test_last_errors(void) { return "Camera error"; }
static bool desk_diagnostics_can_resume(void) { return true; }
static int desk_ota_report_result(void) { step("R");return 0; }
static void desk_ota_ui_boot_result(graphics_port_t *g) { (void)g;step("U"); }
'''
TEST = r'''
static void reset(void)
{ trace[0]=0;checks=confirms=0;pending_image=false;busy=updating=false;
  voice_was_started=false;quiesced=1;check_status=confirm_status=0;
  sensor_status=light_status=breathing_status=app_status=network_status=0;
  probes=breathing_starts=light_cleanups=0;board_ready=false;
  s_ota_validation_pending=s_voice_ready=s_network_ready=s_audio_transport_ready=false; }
int main(void)
{
 reset();assert(desk_companion_startup_start()==0);
 assert(checks==0 && confirms==1 && strcmp(trace,"LPHVAW")==0);
 assert(probes==1 && breathing_starts==1 && !light_cleanups);
 reset();sensor_status=DESK_COMPANION_STATUS_NOT_FOUND;
 assert(desk_companion_startup_start()==0 && !breathing_starts && probes==1);
 assert(strcmp(trace,"LPVAW")==0);
 reset();sensor_status=DESK_COMPANION_STATUS_TIMEOUT;
 assert(desk_companion_startup_start()==0 && !breathing_starts && probes==1);
 reset();light_status=DESK_COMPANION_STATUS_NO_MEMORY;
 assert(desk_companion_startup_start()==0 && !breathing_starts && probes==1);
 reset();breathing_status=DESK_COMPANION_STATUS_NO_MEMORY;
 assert(desk_companion_startup_start()==0 && breathing_starts==1);
 reset();app_status=DESK_COMPANION_STATUS_FAILURE;
 assert(desk_companion_startup_start()==app_status && light_cleanups==1);
 assert(strcmp(trace,"LPHVAD")==0);
 reset();network_status=DESK_COMPANION_STATUS_FAILURE;
 assert(desk_companion_startup_start()==network_status && light_cleanups==1);
 assert(strcmp(trace,"LPHVAWD")==0);
 reset();pending_image=true;assert(desk_companion_startup_start()==0);
 assert(checks==0 && confirms==0 && strcmp(trace,"LPHAW")==0);
 assert(probes==1 && breathing_starts==1);
 trace[0]=0;s_ota_validation_pending=true;void *handle=(void*)1;
 assert(!startup_ota_validate(&handle));s_network_ready=true;
 assert(!startup_ota_validate(&handle));s_voice_ready=s_audio_transport_ready=true;
 voice_was_started=true;busy=true;assert(!startup_ota_validate(&handle));
 busy=false;assert(startup_ota_validate(&handle));
 assert(strcmp(trace,"BQCSVRUE")==0);
 assert(checks==1 && confirms==1 && !s_ota_validation_pending && !updating);
 assert(!startup_ota_validate(&handle) && checks==1);
 reset();s_ota_validation_pending=s_voice_ready=s_network_ready=s_audio_transport_ready=true;
 voice_was_started=true;check_status=confirm_status=-7;
 assert(startup_ota_validate(&handle));assert(strcmp(trace,"BQCSF")==0 && updating);
 reset();s_ota_validation_pending=s_voice_ready=s_network_ready=s_audio_transport_ready=true;
 quiesced=0;confirm_status=-7;
 assert(startup_ota_validate(&handle));assert(checks==0 && strcmp(trace,"BQF")==0 && updating);
 puts("PASS boot: ACK gates breathing on normal/OTA boot; sensor/LED failures are nonfatal; startup failure cleans LED; OTA voice gate, exclusive diagnostics and confirmation preserved");
}
'''

if __name__ == "__main__":
    compiler = Path("C:/msys64/ucrt64/bin/gcc.exe")
    env = os.environ.copy()
    env["PATH"] = str(compiler.parent) + os.pathsep + env["PATH"]
    root = (ROOT / "main/Desk_Companion_startup.c").read_text(encoding="utf-8")
    app = (ROOT / "main/App/Desk_Companion_xiaozhi_app.c").read_text(encoding="utf-8")
    source = PREFIX + extract_function(root, "startup_abort")
    source += extract_function(root, "startup_status_light_start")
    source += extract_function(root, "desk_companion_startup_start")
    source += extract_function(app, "startup_ota_validate") + TEST
    with tempfile.TemporaryDirectory(prefix="ota-boot-") as temporary:
        path = Path(temporary) / "boot.c"
        path.write_text(source, encoding="utf-8")
        executable = path.with_suffix(".exe")
        subprocess.run([str(compiler), "-std=c17", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "main/Impl"),
                        str(path), "-o", str(executable)], env=env, check=True)
        subprocess.run([str(executable)], env=env, check=True)
