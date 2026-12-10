"""主机执行实际固件排序工作函数；仅替换 SDK/RTOS 接口，不复制协议实现。

Linux: python3 firmware_order_test.py <esp_xiaozhi_hybrid.c> <cJSON目录>
"""
import pathlib
import subprocess
import sys
import tempfile

source = pathlib.Path(sys.argv[1]).resolve()
cjson = pathlib.Path(sys.argv[2]).resolve()
header = r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
typedef int esp_err_t;
typedef uintptr_t esp_xiaozhi_transport_handle_t;
typedef uintptr_t esp_xiaozhi_hybrid_handle_t;
typedef uintptr_t esp_xiaozhi_mqtt_handle_t;
typedef uintptr_t esp_xiaozhi_websocket_handle_t;
typedef void *QueueHandle_t;
typedef void *SemaphoreHandle_t;
typedef void *TaskHandle_t;
typedef uint32_t TickType_t;
typedef struct {
 int (*on_message_callback)(uintptr_t,const char*,size_t,const char*,size_t);
 int (*on_binary_callback)(uintptr_t,const uint8_t*,size_t);
 int (*on_connected_callback)(uintptr_t);
 int (*on_disconnected_callback)(uintptr_t);
 int (*on_error_callback)(uintptr_t,int);
} esp_xiaozhi_transport_callbacks_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_STATE 1
#define ESP_ERR_INVALID_ARG 2
#define ESP_ERR_INVALID_SIZE 3
#define ESP_ERR_INVALID_RESPONSE 4
#define ESP_ERR_NO_MEM 5
#define ESP_ERR_TIMEOUT 6
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define portMAX_DELAY UINT32_MAX
#define pdMS_TO_TICKS(x) (x)
QueueHandle_t xQueueCreate(int,int);
int xQueueSend(QueueHandle_t,const void*,uint32_t);
int xQueueReceive(QueueHandle_t,void*,uint32_t);
void vQueueDelete(QueueHandle_t);
SemaphoreHandle_t xSemaphoreCreateMutex(void);
SemaphoreHandle_t xSemaphoreCreateBinary(void);
int xSemaphoreTake(SemaphoreHandle_t,uint32_t);
int xSemaphoreGive(SemaphoreHandle_t);
void vSemaphoreDelete(SemaphoreHandle_t);
TickType_t xTaskGetTickCount(void);
int xTaskCreate(void(*)(void*),const char*,int,void*,int,void*);
void vTaskDelete(void*);
void vTaskSuspend(void*);
void vTaskDeleteWithCaps(void*);
int xTaskCreateWithCaps(void(*)(void*),const char*,int,void*,int,void*,unsigned);
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
int esp_xiaozhi_mqtt_init(uintptr_t*);
int esp_xiaozhi_mqtt_set_callbacks(uintptr_t,uintptr_t,const esp_xiaozhi_transport_callbacks_t*);
int esp_xiaozhi_mqtt_start(uintptr_t,bool);
int esp_xiaozhi_mqtt_stop(uintptr_t);
int esp_xiaozhi_mqtt_deinit(uintptr_t);
int esp_xiaozhi_mqtt_send_text(uintptr_t,const char*);
int esp_xiaozhi_websocket_init(uintptr_t*);
int esp_xiaozhi_websocket_set_callbacks(uintptr_t,uintptr_t,const esp_xiaozhi_transport_callbacks_t*);
int esp_xiaozhi_websocket_start(uintptr_t);
int esp_xiaozhi_websocket_start_video(uintptr_t,uint32_t);
void esp_xiaozhi_hybrid_stop_video(uintptr_t);
int esp_xiaozhi_websocket_stop(uintptr_t);
int esp_xiaozhi_websocket_deinit(uintptr_t);
int esp_xiaozhi_websocket_send_binary(uintptr_t,const uint8_t*,size_t);
'''
test = r'''
#include <assert.h>
#include <stdio.h>
#include HYBRID_SOURCE
static hybrid_event_t input[128];
static size_t head,tail;
static unsigned now,delay_stop;
static int connected,disconnected,errors;
static char delivered[32];
static size_t delivered_count;
static SemaphoreHandle_t taken_mutex;
static int video_tokens;
static unsigned video_sends,video_stops,video_destroys;
static bool video_wrong_epoch,video_missing_marker,video_send_failure;
static esp_xiaozhi_transport_callbacks_t video_callbacks;
static uintptr_t video_owner;
int xSemaphoreTake(SemaphoreHandle_t q,uint32_t timeout) {
 (void)timeout;
 if(q==(void*)3) {if(!video_tokens) return pdFALSE;--video_tokens;return pdTRUE;}
 assert(q==(void*)2);taken_mutex=q;return pdTRUE;
}
int xQueueSend(QueueHandle_t q,const void *e,uint32_t timeout) {
 (void)q;(void)timeout;input[tail++]=*(const hybrid_event_t*)e;return pdTRUE;
}
int xQueueReceive(QueueHandle_t q,void *e,uint32_t timeout) {
 (void)q;now+=timeout;
 if(head==tail || (input[head].kind==HYBRID_STOP && delay_stop-- > 0)) return pdFALSE;
 *(hybrid_event_t*)e=input[head++];return pdTRUE;
}
TickType_t xTaskGetTickCount(void) {return now;}
int xSemaphoreGive(SemaphoreHandle_t q) {if(q==(void*)3) video_tokens=1;return pdTRUE;}
int esp_xiaozhi_websocket_init(uintptr_t*h) {*h=77;return ESP_OK;}
int esp_xiaozhi_websocket_set_callbacks(uintptr_t h,uintptr_t owner,const esp_xiaozhi_transport_callbacks_t*c) {
 assert(h==77);video_callbacks=*c;video_owner=owner;return ESP_OK;
}
int esp_xiaozhi_websocket_start_video(uintptr_t h,uint32_t epoch) {
 assert(h==77 && epoch==7);
 if(!video_missing_marker) {
  uint8_t marker[]={'X','Z','V','0',0,0,0,7};if(video_wrong_epoch) marker[7]=8;
  video_callbacks.on_binary_callback(video_owner,marker,sizeof(marker));
 }
 return ESP_OK;
}
int esp_xiaozhi_websocket_stop(uintptr_t h) {assert(h==77);++video_stops;video_callbacks.on_disconnected_callback(video_owner);return ESP_OK;}
int esp_xiaozhi_websocket_deinit(uintptr_t h) {assert(h==77);++video_destroys;return ESP_OK;}
int esp_xiaozhi_websocket_send_binary(uintptr_t h,const uint8_t*d,size_t n) {
 assert(h==77 && taken_mutex==(void*)2 && n==16 && memcmp(d,"MJF0",4)==0);
 ++video_sends;return video_send_failure ? ESP_FAIL : ESP_OK;
}
void vTaskDelete(void *p) {(void)p;}
void vTaskSuspend(void *p) {(void)p;}
static int on_connected(uintptr_t h) {(void)h;connected++;return 0;}
static int on_disconnected(uintptr_t h) {(void)h;disconnected++;return 0;}
static int on_error(uintptr_t h,int e) {(void)h;(void)e;errors++;return 0;}
static int on_text(uintptr_t h,const char*t,size_t n,const char*d,size_t s) {
 (void)h;(void)t;(void)n;(void)s;cJSON *r=cJSON_Parse(d);
 delivered[delivered_count++]=cJSON_GetObjectItem(r,"tag")->valuestring[0];cJSON_Delete(r);return 0;
}
static int on_audio(uintptr_t h,const uint8_t*d,size_t n) {
 (void)h;assert(n==1);delivered[delivered_count++]=(char)d[0];return 0;
}
static void init(hybrid_context_t *c) {
 memset(c,0,sizeof(*c));head=tail=now=delay_stop=0;connected=disconnected=errors=0;
 memset(delivered,0,sizeof(delivered));delivered_count=0;
 c->callbacks=(esp_xiaozhi_transport_callbacks_t){on_text,on_audio,on_connected,on_disconnected,on_error};
 atomic_init(&c->fault,false);atomic_init(&c->ready,false);atomic_init(&c->epoch,0);
}
static void ready(hybrid_context_t*c) {
 hybrid_enqueue(c,HYBRID_MQTT_CONNECTED,NULL,0);hybrid_enqueue(c,HYBRID_WS_CONNECTED,NULL,0);
 const uint8_t marker[]={'X','Z','0','0',0,0,0,7};hybrid_enqueue(c,HYBRID_BINARY,marker,8);
}
static void text(hybrid_context_t*c,int epoch,int sequence,char tag) {
 char body[120];snprintf(body,sizeof(body),"{\"hybrid_epoch\":%d,\"hybrid_seq\":%d,\"tag\":\"%c\"}",epoch,sequence,tag);
 assert(hybrid_enqueue(c,HYBRID_TEXT,body,strlen(body))==ESP_OK);
}
static void stop(hybrid_context_t*c) {hybrid_enqueue(c,HYBRID_STOP,NULL,0);}
int main(void) {
 hybrid_context_t c;
 init(&c);ready(&c);text(&c,6,1,'x');text(&c,7,4,'d');text(&c,7,2,'b');text(&c,7,2,'b');
 const uint8_t audio[]={'X','Z','0','1',0,0,0,7,0,0,0,3,'c'};
 hybrid_enqueue(&c,HYBRID_BINARY,audio,sizeof(audio));text(&c,7,1,'a');text(&c,7,1,'a');stop(&c);
 hybrid_worker(&c);assert(strcmp(delivered,"abcd")==0 && connected==1 && errors==0);
 puts("PASS: actual firmware orders text/audio, rejects old epoch and removes duplicates");
 init(&c);ready(&c);text(&c,7,2,'b');stop(&c);delay_stop=45;hybrid_worker(&c);
 assert(errors==1 && disconnected==1 && delivered_count==0 && c.pending_count==0);
 puts("PASS: actual firmware times out missing sequence and clears pending audio");
 init(&c);ready(&c);hybrid_enqueue(&c,HYBRID_DISCONNECTED,NULL,0);stop(&c);hybrid_worker(&c);
 assert(errors==1 && disconnected==1 && !atomic_load(&c.ready));
 puts("PASS: actual firmware ends both-channel session on disconnect");
 init(&c);stop(&c);delay_stop=130;hybrid_worker(&c);assert(errors==1 && connected==0);
 puts("PASS: actual firmware times out incomplete dual-channel connection");
 init(&c);atomic_store(&c.ready,true);atomic_store(&c.epoch,7);
 atomic_init(&c.video_ready,false);c.video_mutex=(void*)2;c.video_opened=(void*)3;
 c.send_mutex=(void*)1;c.uplink_sequence=99;
 const uint8_t jpeg[]="MJF0abcdefgh1234";
 assert(esp_xiaozhi_hybrid_start_video((uintptr_t)&c)==ESP_OK && atomic_load(&c.video_ready));
 assert(esp_xiaozhi_hybrid_send_video((uintptr_t)&c,jpeg,16)==ESP_OK && video_sends==1);
 assert(c.uplink_sequence==99 && !atomic_load(&c.fault));
 video_send_failure=true;
 assert(esp_xiaozhi_hybrid_send_video((uintptr_t)&c,jpeg,16)==ESP_FAIL && !atomic_load(&c.video_ready));
 assert(!atomic_load(&c.fault) && atomic_load(&c.ready));
 esp_xiaozhi_hybrid_stop_video((uintptr_t)&c);assert(c.video==0 && video_stops==1 && video_destroys==1);
 video_send_failure=false;video_wrong_epoch=true;
 assert(esp_xiaozhi_hybrid_start_video((uintptr_t)&c)==ESP_ERR_INVALID_STATE && c.video==0);
 video_wrong_epoch=false;video_missing_marker=true;
 assert(esp_xiaozhi_hybrid_start_video((uintptr_t)&c)==ESP_ERR_TIMEOUT && c.video==0);
 video_missing_marker=false;
 assert(esp_xiaozhi_hybrid_start_video((uintptr_t)&c)==ESP_OK);
 hybrid_video_disconnected((uintptr_t)&c);
 assert(esp_xiaozhi_hybrid_send_video((uintptr_t)&c,jpeg,16)==ESP_ERR_INVALID_STATE);
 assert(c.uplink_sequence==99 && atomic_load(&c.ready) && !atomic_load(&c.fault));
 esp_xiaozhi_hybrid_stop_video((uintptr_t)&c);
 puts("PASS: independent video lock/sequence, epoch validation, timeout cleanup, reopen and fault isolation");
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="xiaozhi-hybrid-firmware-") as directory:
    root = pathlib.Path(directory)
    (root / "freertos").mkdir()
    (root / "shim.h").write_text(header)
    for name in ["freertos/FreeRTOS.h", "freertos/task.h", "freertos/queue.h", "freertos/semphr.h",
                 "freertos/idf_additions.h", "esp_heap_caps.h",
                 "esp_xiaozhi_hybrid.h", "esp_xiaozhi_mqtt.h", "esp_xiaozhi_websocket.h"]:
        (root / name).write_text('#include "shim.h"\n')
    (root / "test.c").write_text(test)
    for psram in (0, 1):
        subprocess.run(["cc", "-std=c11", "-O1", "-ffunction-sections", "-fdata-sections",
                    "-fsanitize=address,undefined", "-Wl,--gc-sections", "-I" + str(root),
                    f"-DCONFIG_SPIRAM={psram}",
                    "-I" + str(cjson), '-DHYBRID_SOURCE="' + str(source) + '"',
                    str(root / "test.c"), str(cjson / "cJSON.c"), "-lm", "-o", str(root / "test")], check=True)
        subprocess.run([str(root / "test")], check=True)
