"""执行真实发送包装器，验证透传、计时、错误与诊断配置；不复制实现。"""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CC = Path('C:/msys64/ucrt64/bin/gcc.exe')
SHIM = r'''
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
typedef void *esp_transport_handle_t;
typedef void *esp_websocket_client_handle_t;
typedef void *TaskHandle_t;
typedef void *QueueHandle_t;
typedef unsigned TickType_t;
typedef int BaseType_t;
typedef int ws_transport_opcodes_t;
typedef int portMUX_TYPE;
typedef unsigned socklen_t;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) ((void)(x))
#define portEXIT_CRITICAL(x) ((void)(x))
#define IPPROTO_TCP 6
#define TCP_NODELAY 1
#define ESP_LOGI(tag, ...) do { (void)(tag); } while (0)
int64_t esp_timer_get_time(void);
TaskHandle_t xTaskGetCurrentTaskHandle(void);
int esp_transport_get_socket(esp_transport_handle_t);
int getsockopt(int,int,int,void*,socklen_t*);
int setsockopt(int,int,int,const void*,socklen_t);
'''
TEST = r'''
#include <assert.h>
#include "trace.c"
#if CONFIG_ESP_XIAOZHI_WS_COALESCE
#include "coalesce.c"
#endif
static int64_t now = 100;
static int option, set_calls, fail_set, fail_send, raw_calls, fd = 7;
static TaskHandle_t task = (void*)1;
static const char *expected_data;
static int expected_length;
int64_t esp_timer_get_time(void) { return now; }
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return task; }
int esp_transport_get_socket(esp_transport_handle_t t) { assert(t==(void*)2); return fd; }
int getsockopt(int f,int p,int o,void*v,socklen_t*s) {
    assert(f==fd && p==6 && o==1 && *s==sizeof(int)); *(int*)v=option; return 0;
}
int setsockopt(int f,int p,int o,const void*v,socklen_t s) {
    assert(f==fd && p==6 && o==1 && s==sizeof(int)); ++set_calls;
    if(fail_set) { errno=5; return -1; } option=*(const int*)v; return 0;
}
#if CONFIG_ESP_XIAOZHI_SEND_TRACE
BaseType_t __real_xQueueTakeMutexRecursive(QueueHandle_t m,TickType_t t) {
    assert(m==(void*)3 && t==9); now+=7; return 1;
}
int __real_esp_transport_poll_write(esp_transport_handle_t t,int ms) {
    assert(t==(void*)2 && ms==9); now+=11; return 1;
}
int __real_esp_websocket_client_send_bin(esp_websocket_client_handle_t c,const char*d,int n,TickType_t t) {
    assert(c==(void*)4 && t==9 && d==expected_data && n==expected_length);
    assert(__wrap_xQueueTakeMutexRecursive((void*)3,t)==1);
    return __wrap_esp_transport_ws_send_raw((void*)2,2,d,n,t);
}
#endif
int __real_esp_transport_write(esp_transport_handle_t t,const char*d,int n,int ms) {
    assert(t==(void*)2 && d && ms>=0 && ms<=9); now+=n<=14?13:17; return n;
}
int __real_esp_transport_ws_send_raw(esp_transport_handle_t t,ws_transport_opcodes_t o,const char*d,int n,int ms) {
    assert(t==(void*)2 && o==2 && d==expected_data && n==expected_length && ms==9);
    ++raw_calls;
#if CONFIG_ESP_XIAOZHI_WS_COALESCE
#if CONFIG_ESP_XIAOZHI_SEND_TRACE
    assert(__wrap_esp_transport_poll_write(t,ms)==1);
#endif
    char header[6]={0x82,(char)(0x80|n),1,2,3,4};
    assert(__wrap_esp_transport_write(t,header,6,ms)==6);
    assert(__wrap_esp_transport_write(t,d,n,ms)==n);
#elif CONFIG_ESP_XIAOZHI_SEND_TRACE
    assert(__wrap_esp_transport_poll_write(t,ms)==1);
    assert(__wrap_esp_transport_write(t,"header",6,ms)==6);
    assert(__wrap_esp_transport_write(t,d,n,ms)==n);
#endif
    return fail_send ? -1 : n;
}
static int send(const char*d,int n) {
    expected_data=d; expected_length=n;
#if CONFIG_ESP_XIAOZHI_WS_COALESCE
    uint8_t workspace[ESP_XIAOZHI_WS_COALESCE_CAPACITY];
    esp_xiaozhi_ws_coalesce_call_t call;
    assert(esp_xiaozhi_ws_coalesce_begin(&call,workspace,sizeof(workspace)));
#endif
#if CONFIG_ESP_XIAOZHI_SEND_TRACE
    int result=__wrap_esp_websocket_client_send_bin((void*)4,d,n,9);
#else
    int result=__wrap_esp_transport_ws_send_raw((void*)2,2,d,n,9);
#endif
#if CONFIG_ESP_XIAOZHI_WS_COALESCE
    esp_xiaozhi_ws_coalesce_end(&call);
#endif
    return result;
}
int main(void) {
    char video[32]="XZ01abcdefghMJF0original payload";
    char copy[32]; memcpy(copy,video,sizeof(video));
    assert(send_trace_kind(NULL,32,12)==-1 && send_trace_kind(video,15,12)==-1);
    assert(send(video,32)==32 && memcmp(video,copy,32)==0 && raw_calls==1);
#if CONFIG_ESP_XIAOZHI_SEND_AB_TEST
    assert(option==0);
    now+=30000000;
    assert(send(video,32)==32 && option==1 && set_calls==1);
#elif CONFIG_ESP_XIAOZHI_WS_TCP_NODELAY
    assert(option==1 && set_calls==1);
#else
    assert(option==0 && set_calls==0);
#endif
    int calls=set_calls;
    assert(send(video,32)==32 && set_calls==calls);
#if CONFIG_ESP_XIAOZHI_SEND_TRACE
    assert(s_ws_stats[0].lock_us==s_ws_stats[0].packets*7);
    assert(s_ws_stats[0].raw_us==s_ws_stats[0].packets*(CONFIG_ESP_XIAOZHI_WS_COALESCE?28:41));
    assert(s_ws_stats[0].header_us==s_ws_stats[0].packets*(CONFIG_ESP_XIAOZHI_WS_COALESCE?0:13));
    assert(s_ws_stats[0].payload_us==s_ws_stats[0].packets*17);
    assert(s_ws_stats[0].poll_us==s_ws_stats[0].packets*11);
    assert(s_ws_stats[0].total_us==s_ws_stats[0].packets*(CONFIG_ESP_XIAOZHI_WS_COALESCE?35:48));
    assert(s_ws_stats[0].writes==s_ws_stats[0].packets*(CONFIG_ESP_XIAOZHI_WS_COALESCE?1:2));
    for(unsigned i=0;i<4;++i) assert(s_slots[i].task==NULL);
    fail_send=1; assert(send(video,32)==-1 && s_ws_stats[0].errors==1); fail_send=0;
    char audio[32]="XZ01abcdefghMUA0audio";
    assert(send(audio,32)==32 && s_ws_stats[1].packets==1);
    esp_xiaozhi_send_trace_hybrid((uint8_t*)video+12,20,23,48,true);
    assert(s_hybrid_stats[0].errors==1 && s_hybrid_stats[0].total_us==71);
    unsigned count=s_ws_stats[0].packets;
    assert(send("unrelated payload",17)==17 && s_ws_stats[0].packets==count);
    // 所有统计槽占用时仍必须发送，不能影响原函数的返回值。
    for(unsigned i=0;i<4;++i) s_slots[i].task=(void*)(uintptr_t)(i+10);
    assert(send(video,32)==32 && s_ws_stats[0].packets==count);
    memset(s_slots,0,sizeof(s_slots));
#endif
    // socket 配置失败不能阻止发送；重连复用 fd 后必须重新核对选项。
    option=1-send_trace_socket_mode(); fail_set=1;
    assert(send(video,32)==32 && option!=send_trace_socket_mode());
    fail_set=0; assert(send(video,32)==32 && option==send_trace_socket_mode());
    char raw_video[32]="MJF0abcdefgh1234raw-video";
    assert(send_trace_kind(raw_video,sizeof(raw_video),12)==0);
    assert(send(raw_video,sizeof(raw_video))==sizeof(raw_video));
    // 双连接交替发送时，诊断缓存不会逐包生成新配置记录。
    for(unsigned i=0;i<20;++i) {fd=7+(i%2);assert(send(raw_video,sizeof(raw_video))==sizeof(raw_video));}
    assert(s_reported_socket_next==2);
    printf("PASS trace=%d nodelay=%d ab=%d: payload/return preserved, errors, reconnect and timing\n",
           CONFIG_ESP_XIAOZHI_SEND_TRACE,CONFIG_ESP_XIAOZHI_WS_TCP_NODELAY,CONFIG_ESP_XIAOZHI_SEND_AB_TEST);
}
'''
# 真实源码包含头部之前需要声明包装函数，和独立编译的链接边界一致。
TEST = TEST.replace('#include "trace.c"', '#include "shim.h"\nint __wrap_esp_transport_ws_send_raw(esp_transport_handle_t,ws_transport_opcodes_t,const char*,int,int);\n#include "trace.c"')
env = os.environ.copy()
env['PATH'] = str(CC.parent) + os.pathsep + env['PATH']
with tempfile.TemporaryDirectory(prefix='media-send-trace-') as directory:
    path = Path(directory)
    (path/'shim.h').write_text(SHIM,encoding='utf-8')
    for name in ['sdkconfig.h','esp_log.h','esp_timer.h','esp_transport.h','esp_transport_ws.h',
                 'esp_websocket_client.h','freertos/FreeRTOS.h','freertos/task.h','freertos/queue.h',
                 'lwip/sockets.h','lwip/tcp.h']:
        target=path/name
        target.parent.mkdir(parents=True,exist_ok=True)
        target.write_text('#include "shim.h"\n',encoding='utf-8')
    (path/'trace.c').write_text((ROOT/'components/espressif__esp_xiaozhi/src/esp_xiaozhi_send_trace.c').read_text(encoding='utf-8'),encoding='utf-8')
    (path/'coalesce.c').write_text((ROOT/'components/espressif__esp_xiaozhi/src/esp_xiaozhi_ws_coalesce.c').read_text(encoding='utf-8'),encoding='utf-8')
    (path/'test.c').write_text(TEST,encoding='utf-8')
    for trace,nodelay,ab,coalesce in [(t,n,a,c) for c in (0,1) for t,n,a in [(0,0,0),(0,1,0),(1,0,0),(1,1,0),(1,1,1)]]:
        subprocess.run([str(CC),'-std=c11','-O1','-I'+str(path),
                        '-I'+str(ROOT/'components/espressif__esp_xiaozhi/src/priv_include'),
                        f'-DCONFIG_ESP_XIAOZHI_SEND_TRACE={trace}',f'-DCONFIG_ESP_XIAOZHI_WS_TCP_NODELAY={nodelay}',
                        f'-DCONFIG_ESP_XIAOZHI_SEND_AB_TEST={ab}',f'-DCONFIG_ESP_XIAOZHI_WS_COALESCE={coalesce}',
                        str(path/'test.c'),'-o',str(path/'test.exe')],check=True,env=env)
        subprocess.run([str(path/'test.exe')],check=True,env=env)
