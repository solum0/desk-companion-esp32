"""编译真实合并写入实现，检查掩码字节、短写、超时、失败与任务隔离。"""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CC = Path('C:/msys64/ucrt64/bin/gcc.exe')
SHIM = r'''
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
typedef void *TaskHandle_t;
typedef void *esp_transport_handle_t;
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) ((void)(x))
#define portEXIT_CRITICAL(x) ((void)(x))
TaskHandle_t xTaskGetCurrentTaskHandle(void);
int64_t esp_timer_get_time(void);
'''
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include "coalesce.c"
static TaskHandle_t task = (void*)1;
static int64_t now;
static unsigned writes;
static int short_size, fail_after = -1, last_timeout;
static uint8_t wire[8208];
static int wire_size;
static bool video;
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return task; }
int64_t esp_timer_get_time(void) { return now; }
static int writer(esp_transport_handle_t t,const char *data,int length,int timeout) {
    assert(t==(void*)9); ++writes; last_timeout=timeout;
    if(fail_after>=0 && wire_size>=fail_after) return 0;
    int n=short_size && short_size<length ? short_size : length;
    memcpy(wire+wire_size,data,n); wire_size+=n; now+=1000;
    return n;
}
static void reset(void) { writes=0; wire_size=0; short_size=0; fail_after=-1; now=0; }
static int frame(int n,int timeout) {
    uint8_t payload[4096]="XZ01abcdefghMJF0";
    if(video) memcpy(payload,"MJF0abcdefgh1234",16);
    for(int i=16;i<n;i++) payload[i]=(uint8_t)i;
    uint8_t saved[4096]; memcpy(saved,payload,n);
    uint8_t header[8]={0x82,0x80,1,2,3,4};
    int h=6;
    if(n<=125) header[1]|=n;
    else {h=8; header[1]|=126;header[2]=n>>8;header[3]=n;header[4]=1;header[5]=2;header[6]=3;header[7]=4;}
    esp_xiaozhi_ws_coalesce_raw_begin((char*)payload,n,timeout);
    // 原厂实现先构造头，再临时 mask 其 tx buffer，返回前恢复。
    for(int i=0;i<n;i++) payload[i]^=header[h-4+i%4];
    assert(esp_xiaozhi_ws_coalesce_write((void*)9,(char*)header,h,timeout,writer)==h);
    assert(writes==0);
    int result=esp_xiaozhi_ws_coalesce_write((void*)9,(char*)payload,n,timeout,writer);
    esp_xiaozhi_ws_coalesce_raw_end();
    for(int i=0;i<n;i++) payload[i]^=header[h-4+i%4];
    assert(memcmp(saved,payload,n)==0);
    if(result==n) {
        assert(wire_size==n+h && memcmp(wire,header,h)==0);
        for(int i=0;i<n;i++) assert((wire[h+i]^header[h-4+i%4])==saved[i]);
    }
    return result;
}
int main(void) {
    uint8_t buffers[5][ESP_XIAOZHI_WS_COALESCE_CAPACITY];
    esp_xiaozhi_ws_coalesce_call_t calls[5];
    assert(!esp_xiaozhi_ws_coalesce_begin(NULL,buffers[0],sizeof(buffers[0])));
    assert(!esp_xiaozhi_ws_coalesce_begin(&calls[0],buffers[0],10));
    assert(esp_xiaozhi_ws_coalesce_begin(&calls[0],buffers[0],sizeof(buffers[0])));
    assert(!esp_xiaozhi_ws_coalesce_begin(&calls[1],buffers[1],sizeof(buffers[1])));
    const int sizes[]={16,125,126,127,4095,4096};
    for(unsigned i=0;i<sizeof(sizes)/sizeof(sizes[0]);i++) {reset();assert(frame(sizes[i],1000)==sizes[i] && writes==1);}
    video=true;
    for(unsigned i=0;i<sizeof(sizes)/sizeof(sizes[0]);i++) {reset();assert(frame(sizes[i],1000)==sizes[i] && writes==1);}
    video=false;
    reset();short_size=100;assert(frame(4096,1000)==4096 && writes==42);
    reset();short_size=100;fail_after=100;assert(frame(500,1000)==-1 && wire_size==100);
    reset();short_size=100;assert(frame(500,1)==-1 && writes==1);
    reset();assert(frame(160,-1)==160 && last_timeout==-1);
    // 无效头在尚未缓存时完整透传，不能吞掉控制/第三方帧。
    reset();esp_xiaozhi_ws_coalesce_raw_begin("XZ01abcdefghMJF0",16,1000);
    assert(esp_xiaozhi_ws_coalesce_write((void*)9,"badhead",7,1000,writer)==7 && writes==1);
    esp_xiaozhi_ws_coalesce_raw_end();
    reset();esp_xiaozhi_ws_coalesce_raw_begin("unrelated",9,1000);
    assert(esp_xiaozhi_ws_coalesce_write((void*)9,"hello",5,1000,writer)==5 && writes==1);
    for(int i=1;i<4;i++) {task=(void*)(uintptr_t)(i+1);assert(esp_xiaozhi_ws_coalesce_begin(&calls[i],buffers[i],sizeof(buffers[i])));}
    task=(void*)5;assert(!esp_xiaozhi_ws_coalesce_begin(&calls[4],buffers[4],sizeof(buffers[4])));
    reset();assert(esp_xiaozhi_ws_coalesce_write((void*)9,"fallback",8,1000,writer)==8 && writes==1);
    for(int i=0;i<4;i++) {task=(void*)(uintptr_t)(i+1);reset();assert(frame(160,1000)==160);esp_xiaozhi_ws_coalesce_end(&calls[i]);}
    for(int i=0;i<4;i++) assert(s_calls[i]==NULL);
    puts("PASS: masked wire bytes, boundaries, partial writes, timeout, failure, fallback and task isolation");
}
'''

env = os.environ.copy()
env['PATH'] = str(CC.parent) + os.pathsep + env['PATH']
with tempfile.TemporaryDirectory(prefix='ws-coalesce-') as directory:
    path = Path(directory)
    (path / 'shim.h').write_text(SHIM, encoding='utf-8')
    for name in ['esp_transport.h', 'esp_timer.h', 'freertos/FreeRTOS.h', 'freertos/task.h']:
        target = path / name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text('#include "shim.h"\n', encoding='utf-8')
    (path / 'coalesce.c').write_text((ROOT / 'components/espressif__esp_xiaozhi/src/esp_xiaozhi_ws_coalesce.c').read_text(encoding='utf-8'), encoding='utf-8')
    (path / 'test.c').write_text(TEST, encoding='utf-8')
    subprocess.run([str(CC), '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-I'+str(path),
                    '-I'+str(ROOT / 'components/espressif__esp_xiaozhi/src/priv_include'),
                    str(path / 'test.c'), '-o', str(path / 'test.exe')], check=True, env=env)
    subprocess.run([str(path / 'test.exe')], check=True, env=env)
