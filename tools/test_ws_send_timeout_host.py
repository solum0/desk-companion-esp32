"""执行实际发送函数，验证视频短暂背压、音频时限及失败后的连接隔离。"""
import os
from pathlib import Path
import subprocess
import tempfile

from test_wifi_reprovision_host import extract_function

ROOT = Path(__file__).resolve().parents[1]
CC = Path("C:/msys64/ucrt64/bin/gcc.exe")
SHIM = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
typedef uintptr_t esp_xiaozhi_websocket_handle_t;
typedef uintptr_t esp_xiaozhi_transport_handle_t;
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_ARG 1
#define ESP_ERR_INVALID_STATE 2
#define ESP_RETURN_ON_FALSE(x,e,...) do { if (!(x)) return e; } while (0)
#define ESP_LOGE(...) ((void)0)
#define pdMS_TO_TICKS(ms) (ms)
#define ESP_XIAOZHI_WS_COALESCE_CAPACITY 4104
typedef struct { int unused; } esp_xiaozhi_ws_coalesce_call_t;
typedef struct {
    bool websocket_connected, video_channel;
    void *websocket_client;
    esp_xiaozhi_transport_handle_t transport_handle;
    struct { void (*on_disconnected_callback)(esp_xiaozhi_transport_handle_t); } callbacks;
    uint8_t *send_workspace;
} esp_xiaozhi_websocket_t;
static unsigned delay_ms, timeout_seen, disconnected, begins, ends;
static bool short_write;
static int esp_websocket_client_send_bin(void *client, const char *data, size_t length, unsigned timeout) {
    assert(client == (void *)1 && data && length == 16);
    timeout_seen = timeout;
    if (delay_ms > timeout) return -1;
    return short_write ? (int)length - 1 : (int)length;
}
#if CONFIG_ESP_XIAOZHI_WS_COALESCE
static bool esp_xiaozhi_ws_coalesce_begin(esp_xiaozhi_ws_coalesce_call_t *call, uint8_t *buffer, size_t size) {
    assert(call && buffer && size == 4104); ++begins; return true;
}
static void esp_xiaozhi_ws_coalesce_end(esp_xiaozhi_ws_coalesce_call_t *call) { assert(call); ++ends; }
#endif
static void on_disconnect(esp_xiaozhi_transport_handle_t handle) { assert(handle == 9); ++disconnected; }
'''
TEST = r'''
int main(void) {
    uint8_t data[16] = {0}, workspace[4104];
    esp_xiaozhi_websocket_t ws = {.websocket_connected=true, .video_channel=true,
        .websocket_client=(void *)1, .transport_handle=9, .callbacks={on_disconnect},
        .send_workspace=workspace};
    uintptr_t handle = (uintptr_t)&ws;
    delay_ms = 1500;
    assert(esp_xiaozhi_websocket_send_binary(handle,data,sizeof(data)) == ESP_OK);
    assert(timeout_seen == 5000 && ws.websocket_connected && disconnected == 0);
    ws.video_channel = false;
    assert(esp_xiaozhi_websocket_send_binary(handle,data,sizeof(data)) == ESP_FAIL);
    assert(timeout_seen == 1000 && !ws.websocket_connected && disconnected == 1);
    ws.video_channel = true; ws.websocket_connected = true; delay_ms = 6000;
    assert(esp_xiaozhi_websocket_send_binary(handle,data,sizeof(data)) == ESP_FAIL);
    assert(!ws.websocket_connected && disconnected == 2);
    assert(esp_xiaozhi_websocket_send_binary(handle,data,sizeof(data)) == ESP_ERR_INVALID_STATE);
    ws.websocket_connected = true; delay_ms = 0; short_write = true;
    assert(esp_xiaozhi_websocket_send_binary(handle,data,sizeof(data)) == ESP_FAIL);
    assert(!ws.websocket_connected && disconnected == 3);
    assert(begins == ends);
    puts("PASS: video tolerates 1500 ms backpressure; audio stays bounded; timeout/short write disconnect safely");
}
'''

source = (ROOT / "components/espressif__esp_xiaozhi/src/esp_xiaozhi_websocket.c").read_text(encoding="utf-8")
env = os.environ.copy()
env["PATH"] = str(CC.parent) + os.pathsep + env["PATH"]
with tempfile.TemporaryDirectory(prefix="ws-send-timeout-") as directory:
    path = Path(directory)
    test = path / "test.c"
    test.write_text(SHIM + extract_function(source, "esp_xiaozhi_websocket_send_binary") + TEST, encoding="utf-8")
    for coalesce in (0, 1):
        exe = path / "test.exe"
        subprocess.run([str(CC), "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1",
                        f"-DCONFIG_ESP_XIAOZHI_WS_COALESCE={coalesce}", str(test), "-o", str(exe)], check=True, env=env)
        subprocess.run([str(exe)], check=True, env=env)
