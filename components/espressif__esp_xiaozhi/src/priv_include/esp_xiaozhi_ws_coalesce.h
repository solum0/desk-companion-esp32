/* SDK 私有同步发送适配，不向 App 暴露传输或任务句柄。 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_transport.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define ESP_XIAOZHI_WS_COALESCE_CAPACITY (4096 + 8)

typedef struct
{
    TaskHandle_t task;
    uint8_t *buffer;
    size_t capacity;
    esp_transport_handle_t parent;
    int payload_length;
    int header_length;
    int64_t deadline_us;
    bool active;
} esp_xiaozhi_ws_coalesce_call_t;

typedef int (*esp_xiaozhi_ws_write_fn_t)(esp_transport_handle_t, const char *, int, int);

bool esp_xiaozhi_ws_coalesce_begin(esp_xiaozhi_ws_coalesce_call_t *call, uint8_t *buffer, size_t capacity);
void esp_xiaozhi_ws_coalesce_end(esp_xiaozhi_ws_coalesce_call_t *call);
void esp_xiaozhi_ws_coalesce_raw_begin(const char *data, int length, int timeout_ms);
void esp_xiaozhi_ws_coalesce_raw_end(void);
int esp_xiaozhi_ws_coalesce_write(esp_transport_handle_t transport, const char *data, int length,
                                 int timeout_ms, esp_xiaozhi_ws_write_fn_t write_fn);
