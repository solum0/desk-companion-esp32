/* 只合并项目音频 Hybrid 帧和独立视频分片；原厂 WebSocket 构造头、mask 和管理连接。
 * 在线程同步调用期间观察公开 write API，避免访问会重置接收状态的 payload getter。 */
#include "esp_xiaozhi_ws_coalesce.h"
#include "esp_timer.h"
#include <string.h>

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static esp_xiaozhi_ws_coalesce_call_t *s_calls[4];

static esp_xiaozhi_ws_coalesce_call_t *ws_coalesce_current(void)
{
    TaskHandle_t task = xTaskGetCurrentTaskHandle();
    esp_xiaozhi_ws_coalesce_call_t *call = NULL;
    portENTER_CRITICAL(&s_mux);
    for (unsigned index = 0; index < 4; ++index)
    {
        if (s_calls[index] != NULL && s_calls[index]->task == task)
        {
            call = s_calls[index];
            break;
        }
    }
    portEXIT_CRITICAL(&s_mux);
    return call;
}

bool esp_xiaozhi_ws_coalesce_begin(esp_xiaozhi_ws_coalesce_call_t *call, uint8_t *buffer, size_t capacity)
{
    if (call == NULL || buffer == NULL || capacity < ESP_XIAOZHI_WS_COALESCE_CAPACITY ||
        ws_coalesce_current() != NULL)
    {
        return false;
    }
    memset(call, 0, sizeof(*call));
    call->task = xTaskGetCurrentTaskHandle();
    call->buffer = buffer;
    call->capacity = capacity;
    bool registered = false;
    portENTER_CRITICAL(&s_mux);
    for (unsigned index = 0; index < 4; ++index)
    {
        if (s_calls[index] == NULL)
        {
            s_calls[index] = call;
            registered = true;
            break;
        }
    }
    portEXIT_CRITICAL(&s_mux);
    return registered;
}

void esp_xiaozhi_ws_coalesce_end(esp_xiaozhi_ws_coalesce_call_t *call)
{
    portENTER_CRITICAL(&s_mux);
    for (unsigned index = 0; index < 4; ++index)
    {
        if (s_calls[index] == call) s_calls[index] = NULL;
    }
    portEXIT_CRITICAL(&s_mux);
}

void esp_xiaozhi_ws_coalesce_raw_begin(const char *data, int length, int timeout_ms)
{
    esp_xiaozhi_ws_coalesce_call_t *call = ws_coalesce_current();
    if (call == NULL) return;
    call->active = data != NULL && length >= 16 && length <= 4096 &&
                   (memcmp(data, "XZ01", 4) == 0 || memcmp(data, "MJF0", 4) == 0);
    call->header_length = 0;
    call->payload_length = length;
    call->deadline_us = timeout_ms < 0 ? -1 : esp_timer_get_time() + (int64_t)timeout_ms * 1000;
}

void esp_xiaozhi_ws_coalesce_raw_end(void)
{
    esp_xiaozhi_ws_coalesce_call_t *call = ws_coalesce_current();
    if (call != NULL) call->active = false;
}

int esp_xiaozhi_ws_coalesce_write(esp_transport_handle_t transport, const char *data, int length,
                                 int timeout_ms, esp_xiaozhi_ws_write_fn_t write_fn)
{
    esp_xiaozhi_ws_coalesce_call_t *call = ws_coalesce_current();
    if (call == NULL || !call->active)
    {
        return write_fn(transport, data, length, timeout_ms);
    }
    if (call->header_length == 0)
    {
        /* 验证原厂头格式；不认识的格式在任何字节发送前回退原路径。 */
        const uint8_t *header = (const uint8_t *)data;
        bool valid = header != NULL && (length == 6 || length == 8) &&
                     (header[0] & 0x0f) == 2 && (header[1] & 0x80) != 0;
        int declared = valid ? header[1] & 0x7f : -1;
        if (valid && length == 8 && declared == 126)
        {
            declared = ((int)header[2] << 8) | header[3];
        }
        else if (valid && (length != 6 || declared >= 126))
        {
            valid = false;
        }
        if (!valid || declared != call->payload_length)
        {
            call->active = false;
            return write_fn(transport, data, length, timeout_ms);
        }
        memcpy(call->buffer, data, (size_t)length);
        call->header_length = length;
        call->parent = transport;
        /* 后续负载写入才提交完整帧；失败必须返回错误，由 SDK 终止连接。 */
        return length;
    }
    call->active = false;
    if (transport != call->parent || data == NULL || length != call->payload_length ||
        (size_t)(length + call->header_length) > call->capacity)
    {
        return -1;
    }
    memcpy(call->buffer + call->header_length, data, (size_t)length);
    int total = length + call->header_length;
    int written = 0;
    do
    {
        int remaining_ms = -1;
        if (call->deadline_us >= 0)
        {
            int64_t remaining_us = call->deadline_us - esp_timer_get_time();
            if (remaining_us < 0 || (written != 0 && remaining_us == 0)) return -1;
            remaining_ms = (int)(remaining_us / 1000);
        }
        int result = write_fn(transport, (const char *)call->buffer + written,
                              total - written, remaining_ms);
        if (result <= 0 || result > total - written) return -1;
        written += result;
    } while (written < total);
    return length;
}
