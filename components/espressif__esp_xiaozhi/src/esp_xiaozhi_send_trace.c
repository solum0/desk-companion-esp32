/* 私有 SDK 性能适配：通过链接包装器观察公开调用，不改动原厂传输实现。
 * 各层时间有包含关系（TLS write 包含其 poll），不能把所有字段直接相加。 */
#include <string.h>
#include <errno.h>
#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_transport.h"
#include "esp_transport_ws.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "lwip/sockets.h"
#include "lwip/tcp.h"
#include "esp_xiaozhi_send_trace.h"
#include "esp_xiaozhi_ws_coalesce.h"

static const char *TAG = "media_send";
static portMUX_TYPE s_trace_mux = portMUX_INITIALIZER_UNLOCKED;
static struct
{
    int fd_plus_one;
    int mode;
} s_reported_sockets[4];
static unsigned s_reported_socket_next;
#if CONFIG_ESP_XIAOZHI_SEND_AB_TEST
static int64_t s_ab_started;
#endif

static int send_trace_kind(const void *data, size_t length, size_t offset)
{
    const uint8_t *bytes = data;
    if (bytes == NULL) return -1;
    if (offset == 12 && length >= 4 && memcmp(bytes, "MJF0", 4) == 0) offset = 0;
    if (length < offset + 4) return -1;
    if (memcmp(bytes + offset, "MJF0", 4) == 0) return 0;
    if (memcmp(bytes + offset, "MUA0", 4) == 0) return 1;
    return -1;
}

static int send_trace_socket_mode(void)
{
#if CONFIG_ESP_XIAOZHI_SEND_AB_TEST
    int64_t started;
    portENTER_CRITICAL(&s_trace_mux);
    started = s_ab_started;
    portEXIT_CRITICAL(&s_trace_mux);
    return started != 0 && esp_timer_get_time() - started >= 30000000;
#else
#if CONFIG_ESP_XIAOZHI_WS_TCP_NODELAY
    return 1;
#else
    return 0;
#endif
#endif
}

static void send_trace_configure_socket(esp_transport_handle_t transport)
{
    int fd = esp_transport_get_socket(transport);
    int requested = send_trace_socket_mode();
    int before = -1, after = -1;
    socklen_t size = sizeof(before);
    if (fd < 0 || getsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &before, &size) != 0) return;
    int error = 0;
    if (before != requested && setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &requested, sizeof(requested)) != 0)
    {
        error = errno;
    }
    size = sizeof(after);
    if (getsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &after, &size) != 0) error = errno;
    bool report;
    portENTER_CRITICAL(&s_trace_mux);
    unsigned slot;
    for (slot = 0; slot < 4; ++slot)
    {
        if (s_reported_sockets[slot].fd_plus_one == fd + 1) break;
    }
    report = slot == 4 || error != 0;
    if (slot == 4) slot = s_reported_socket_next++ % 4;
    report |= s_reported_sockets[slot].mode != after || before != requested;
    /* 两条 WSS 交替上传时，只报告各 socket 的配置变化，避免逐包刷串口。 */
    s_reported_sockets[slot].fd_plus_one = fd + 1;
    s_reported_sockets[slot].mode = after;
    portEXIT_CRITICAL(&s_trace_mux);
    if (report)
    {
        ESP_LOGI(TAG, "Socket TCP_NODELAY: fd=%d before=%d requested=%d after=%d errno=%d",
                 fd, before, requested, after, error);
    }
}

#if CONFIG_ESP_XIAOZHI_SEND_TRACE
typedef struct
{
    uint32_t lock_us;
    uint32_t raw_us;
    uint32_t poll_us;
    uint32_t header_us;
    uint32_t payload_us;
    unsigned locks;
    unsigned writes;
    unsigned raw_calls;
} send_trace_call_t;

typedef struct
{
    TaskHandle_t task;
    send_trace_call_t *call;
} send_trace_slot_t;

/* 不占用 FreeRTOS 的线程局部槽。指针仅在对应任务的同步调用期间有效。 */
static send_trace_slot_t s_slots[4];

static send_trace_call_t *send_trace_current(void)
{
    TaskHandle_t task = xTaskGetCurrentTaskHandle();
    send_trace_call_t *call = NULL;
    portENTER_CRITICAL(&s_trace_mux);
    for (unsigned index = 0; index < 4; ++index)
    {
        if (s_slots[index].task == task) call = s_slots[index].call;
    }
    portEXIT_CRITICAL(&s_trace_mux);
    return call;
}

static int send_trace_register(send_trace_call_t *call)
{
    TaskHandle_t task = xTaskGetCurrentTaskHandle();
    int slot = -1;
    portENTER_CRITICAL(&s_trace_mux);
    for (unsigned index = 0; index < 4; ++index)
    {
        if (s_slots[index].task == NULL)
        {
            s_slots[index].task = task;
            s_slots[index].call = call;
            slot = (int)index;
            break;
        }
    }
    portEXIT_CRITICAL(&s_trace_mux);
    return slot;
}

typedef struct
{
    int64_t started;
    int mode;
    unsigned packets;
    unsigned errors;
    uint64_t bytes;
    uint64_t total_us;
    uint64_t lock_us;
    uint64_t raw_us;
    uint64_t poll_us;
    uint64_t header_us;
    uint64_t payload_us;
    uint32_t maximum_us;
    unsigned locks;
    unsigned writes;
    unsigned raw_calls;
} send_trace_stats_t;

static send_trace_stats_t s_ws_stats[2];
static send_trace_stats_t s_hybrid_stats[2];

static void send_trace_report(const char *layer, int kind, const send_trace_stats_t *stats, int64_t now)
{
    unsigned count = stats->packets ? stats->packets : 1;
    ESP_LOGI(TAG, "Trace %s %s nodelay=%d: packets=%u errors=%u elapsed=%u ms bytes/packet=%u; total=%u us lock=%u us raw=%u us poll=%u us header=%u us payload=%u us max=%u us; locks=%u writes=%u raw_calls=%u",
             layer, kind == 0 ? "video" : "audio", stats->mode, stats->packets, stats->errors,
             (unsigned)((now - stats->started) / 1000), (unsigned)(stats->bytes / count),
             (unsigned)(stats->total_us / count), (unsigned)(stats->lock_us / count),
             (unsigned)(stats->raw_us / count), (unsigned)(stats->poll_us / count),
             (unsigned)(stats->header_us / count), (unsigned)(stats->payload_us / count),
             stats->maximum_us, stats->locks, stats->writes, stats->raw_calls);
}

static void send_trace_observe(send_trace_stats_t *target, const char *layer, int kind, size_t length,
                               uint32_t total_us, const send_trace_call_t *call, bool error)
{
    int64_t now = esp_timer_get_time();
    int mode = send_trace_socket_mode();
    send_trace_stats_t snapshot = {0};
    bool report = false;
    portENTER_CRITICAL(&s_trace_mux);
    if (target->packets != 0 && (target->mode != mode || now - target->started >= 10000000))
    {
        snapshot = *target;
        report = true;
        memset(target, 0, sizeof(*target));
    }
    if (target->packets == 0)
    {
        target->started = now;
        target->mode = mode;
    }
    ++target->packets;
    target->errors += error;
    target->bytes += length;
    target->total_us += total_us;
    target->lock_us += call->lock_us;
    target->raw_us += call->raw_us;
    target->poll_us += call->poll_us;
    target->header_us += call->header_us;
    target->payload_us += call->payload_us;
    target->locks += call->locks;
    target->writes += call->writes;
    target->raw_calls += call->raw_calls;
    if (total_us > target->maximum_us) target->maximum_us = total_us;
    portEXIT_CRITICAL(&s_trace_mux);
    if (report) send_trace_report(layer, kind, &snapshot, now);
}

int __real_esp_websocket_client_send_bin(esp_websocket_client_handle_t client, const char *data, int length, TickType_t timeout);
int __wrap_esp_websocket_client_send_bin(esp_websocket_client_handle_t client, const char *data, int length, TickType_t timeout)
{
    int kind = length >= 0 ? send_trace_kind(data, (size_t)length, 12) : -1;
    if (kind < 0) return __real_esp_websocket_client_send_bin(client, data, length, timeout);
    send_trace_call_t call = {0};
    int slot = send_trace_register(&call);
    int64_t started = esp_timer_get_time();
    int result = __real_esp_websocket_client_send_bin(client, data, length, timeout);
    uint32_t elapsed = (uint32_t)(esp_timer_get_time() - started);
    if (slot >= 0)
    {
        portENTER_CRITICAL(&s_trace_mux);
        memset(&s_slots[slot], 0, sizeof(s_slots[slot]));
        portEXIT_CRITICAL(&s_trace_mux);
        send_trace_observe(&s_ws_stats[kind], "ws", kind, (size_t)length, elapsed, &call, result != length);
    }
    return result;
}

BaseType_t __real_xQueueTakeMutexRecursive(QueueHandle_t mutex, TickType_t timeout);
BaseType_t __wrap_xQueueTakeMutexRecursive(QueueHandle_t mutex, TickType_t timeout)
{
    send_trace_call_t *call = send_trace_current();
    int64_t started = call != NULL ? esp_timer_get_time() : 0;
    BaseType_t result = __real_xQueueTakeMutexRecursive(mutex, timeout);
    if (call != NULL)
    {
        call->lock_us += (uint32_t)(esp_timer_get_time() - started);
        ++call->locks;
    }
    return result;
}

int __real_esp_transport_poll_write(esp_transport_handle_t transport, int timeout_ms);
int __wrap_esp_transport_poll_write(esp_transport_handle_t transport, int timeout_ms)
{
    send_trace_call_t *call = send_trace_current();
    int64_t started = call != NULL ? esp_timer_get_time() : 0;
    int result = __real_esp_transport_poll_write(transport, timeout_ms);
    if (call != NULL) call->poll_us += (uint32_t)(esp_timer_get_time() - started);
    return result;
}

int __real_esp_transport_write(esp_transport_handle_t transport, const char *data, int length, int timeout_ms);
static int send_trace_write(esp_transport_handle_t transport, const char *data, int length, int timeout_ms)
{
    send_trace_call_t *call = send_trace_current();
    int64_t started = call != NULL ? esp_timer_get_time() : 0;
    int result = __real_esp_transport_write(transport, data, length, timeout_ms);
    if (call != NULL)
    {
        uint32_t elapsed = (uint32_t)(esp_timer_get_time() - started);
        if (length <= 14) call->header_us += elapsed;
        else call->payload_us += elapsed;
        ++call->writes;
    }
    return result;
}

void esp_xiaozhi_send_trace_hybrid(const uint8_t *data, size_t length, uint32_t lock_us, uint32_t send_us, bool error)
{
    int kind = send_trace_kind(data, length, 0);
    if (kind < 0) return;
    send_trace_call_t call = {.lock_us = lock_us};
    send_trace_observe(&s_hybrid_stats[kind], "hybrid", kind, length,
                       lock_us + send_us, &call, error);
}
#endif

#if CONFIG_ESP_XIAOZHI_SEND_TRACE || CONFIG_ESP_XIAOZHI_WS_COALESCE
#if !CONFIG_ESP_XIAOZHI_SEND_TRACE
int __real_esp_transport_write(esp_transport_handle_t transport, const char *data, int length, int timeout_ms);
#define send_trace_write __real_esp_transport_write
#endif

int __wrap_esp_transport_write(esp_transport_handle_t transport, const char *data, int length, int timeout_ms)
{
#if CONFIG_ESP_XIAOZHI_WS_COALESCE
    return esp_xiaozhi_ws_coalesce_write(transport, data, length, timeout_ms, send_trace_write);
#else
    return send_trace_write(transport, data, length, timeout_ms);
#endif
}
#endif

int __real_esp_transport_ws_send_raw(esp_transport_handle_t transport, ws_transport_opcodes_t opcode,
                                     const char *data, int length, int timeout_ms);
int __wrap_esp_transport_ws_send_raw(esp_transport_handle_t transport, ws_transport_opcodes_t opcode,
                                     const char *data, int length, int timeout_ms)
{
    bool media = data != NULL && length >= 12 &&
                 (memcmp(data, "XZ01", 4) == 0 || memcmp(data, "MJF0", 4) == 0);
    if (media)
    {
#if CONFIG_ESP_XIAOZHI_SEND_AB_TEST
        if (send_trace_kind(data, (size_t)length, 12) == 0)
        {
            portENTER_CRITICAL(&s_trace_mux);
            if (s_ab_started == 0) s_ab_started = esp_timer_get_time();
            portEXIT_CRITICAL(&s_trace_mux);
        }
#endif
        send_trace_configure_socket(transport);
    }
#if CONFIG_ESP_XIAOZHI_SEND_TRACE
    send_trace_call_t *call = send_trace_current();
    int64_t started = call != NULL ? esp_timer_get_time() : 0;
#endif
#if CONFIG_ESP_XIAOZHI_WS_COALESCE
    esp_xiaozhi_ws_coalesce_raw_begin(data, length, timeout_ms);
#endif
    int result = __real_esp_transport_ws_send_raw(transport, opcode, data, length, timeout_ms);
#if CONFIG_ESP_XIAOZHI_WS_COALESCE
    esp_xiaozhi_ws_coalesce_raw_end();
#endif
#if CONFIG_ESP_XIAOZHI_SEND_TRACE
    if (call != NULL)
    {
        call->raw_us += (uint32_t)(esp_timer_get_time() - started);
        ++call->raw_calls;
    }
#endif
    return result;
}
