#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <cJSON.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"
#include "esp_xiaozhi_hybrid.h"
#include "esp_xiaozhi_mqtt.h"
#include "esp_xiaozhi_websocket.h"
#if CONFIG_ESP_XIAOZHI_SEND_TRACE
#include "esp_timer.h"
#include "esp_xiaozhi_send_trace.h"
#endif

#define HYBRID_QUEUE_SIZE 64
#define HYBRID_MAX_MESSAGE 32768
#define HYBRID_GAP_TIMEOUT_MS 10000

typedef enum
{
    HYBRID_MQTT_CONNECTED,
    HYBRID_WS_CONNECTED,
    HYBRID_DISCONNECTED,
    HYBRID_TEXT,
    HYBRID_BINARY,
    HYBRID_STOP,
} hybrid_event_kind_t;

typedef struct
{
    hybrid_event_kind_t kind;
    uint8_t *data;
    size_t size;
    uint32_t epoch;
    uint32_t sequence;
} hybrid_event_t;

typedef struct
{
    esp_xiaozhi_transport_handle_t owner;
    esp_xiaozhi_transport_callbacks_t callbacks;
    esp_xiaozhi_mqtt_handle_t mqtt;
    esp_xiaozhi_websocket_handle_t websocket;
    esp_xiaozhi_websocket_handle_t video;
    QueueHandle_t queue;
    SemaphoreHandle_t exited;
    TaskHandle_t worker;
    SemaphoreHandle_t send_mutex;
    SemaphoreHandle_t video_mutex;
    SemaphoreHandle_t video_opened;
    atomic_bool video_ready;
    atomic_bool fault;
    atomic_bool ready;
    atomic_uint_least32_t epoch;
    uint32_t uplink_sequence;
    bool mqtt_ready;
    bool ws_ready;
    bool reported_fault;
    hybrid_event_t pending[HYBRID_QUEUE_SIZE];
    size_t pending_count;
    uint32_t expected_sequence;
    TickType_t last_progress;
    TickType_t started_at;
} hybrid_context_t;

static uint32_t hybrid_read_u32(const uint8_t *data)
{
    return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
           ((uint32_t)data[2] << 8) | (uint32_t)data[3];
}

static void hybrid_write_u32(uint8_t *data, uint32_t value)
{
    data[0] = (uint8_t)(value >> 24);
    data[1] = (uint8_t)(value >> 16);
    data[2] = (uint8_t)(value >> 8);
    data[3] = (uint8_t)value;
}

static esp_err_t hybrid_enqueue(hybrid_context_t *context, hybrid_event_kind_t kind,
                                const void *data, size_t size)
{
    hybrid_event_t event = {.kind = kind, .size = size};
    if (atomic_load(&context->fault))
    {
        return ESP_ERR_INVALID_STATE;
    }
    if (size > HYBRID_MAX_MESSAGE)
    {
        atomic_store(&context->fault, true);
        return ESP_ERR_INVALID_SIZE;
    }
    if (size > 0)
    {
        event.data = malloc(size + 1);
        if (event.data == NULL)
        {
            atomic_store(&context->fault, true);
            return ESP_ERR_NO_MEM;
        }
        memcpy(event.data, data, size);
        event.data[size] = 0;
    }
    if (xQueueSend(context->queue, &event, pdMS_TO_TICKS(100)) != pdTRUE)
    {
        free(event.data);
        atomic_store(&context->fault, true);
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

static esp_err_t hybrid_mqtt_connected(esp_xiaozhi_transport_handle_t handle)
{
    return hybrid_enqueue((hybrid_context_t *)handle, HYBRID_MQTT_CONNECTED, NULL, 0);
}

static esp_err_t hybrid_ws_connected(esp_xiaozhi_transport_handle_t handle)
{
    return hybrid_enqueue((hybrid_context_t *)handle, HYBRID_WS_CONNECTED, NULL, 0);
}

static esp_err_t hybrid_disconnected(esp_xiaozhi_transport_handle_t handle)
{
    return hybrid_enqueue((hybrid_context_t *)handle, HYBRID_DISCONNECTED, NULL, 0);
}

static esp_err_t hybrid_error(esp_xiaozhi_transport_handle_t handle, esp_err_t error)
{
    (void)error;
    atomic_store(&((hybrid_context_t *)handle)->fault, true);
    return ESP_OK;
}

static esp_err_t hybrid_message(esp_xiaozhi_transport_handle_t handle, const char *topic,
                                size_t topic_size, const char *data, size_t size)
{
    (void)topic;
    (void)topic_size;
    return hybrid_enqueue((hybrid_context_t *)handle, HYBRID_TEXT, data, size);
}

static esp_err_t hybrid_audio(esp_xiaozhi_transport_handle_t handle,
                              const uint8_t *data, size_t size)
{
    return hybrid_enqueue((hybrid_context_t *)handle, HYBRID_BINARY, data, size);
}

static esp_err_t hybrid_reject_ws_text(esp_xiaozhi_transport_handle_t handle,
                                      const char *topic, size_t topic_size,
                                      const char *data, size_t size)
{
    (void)topic;
    (void)topic_size;
    (void)data;
    (void)size;
    return hybrid_error(handle, ESP_ERR_INVALID_RESPONSE);
}

static void hybrid_clear_pending(hybrid_context_t *context)
{
    for (size_t index = 0; index < context->pending_count; index++)
    {
        free(context->pending[index].data);
    }
    context->pending_count = 0;
}

static bool hybrid_parse_sequence(hybrid_event_t *event)
{
    if (event->kind == HYBRID_BINARY)
    {
        if (event->size <= 12 || memcmp(event->data, "XZ01", 4) != 0)
        {
            return false;
        }
        event->epoch = hybrid_read_u32(event->data + 4);
        event->sequence = hybrid_read_u32(event->data + 8);
        return event->epoch > 0 && event->sequence > 0;
    }
    cJSON *root = cJSON_ParseWithLength((const char *)event->data, event->size);
    cJSON *epoch = cJSON_GetObjectItem(root, "hybrid_epoch");
    cJSON *sequence = cJSON_GetObjectItem(root, "hybrid_seq");
    bool valid = cJSON_IsObject(root) && cJSON_IsNumber(epoch) && cJSON_IsNumber(sequence) &&
                 epoch->valuedouble >= 1 && epoch->valuedouble < UINT32_MAX &&
                 sequence->valuedouble >= 1 && sequence->valuedouble < UINT32_MAX;
    if (valid)
    {
        event->epoch = (uint32_t)epoch->valuedouble;
        event->sequence = (uint32_t)sequence->valuedouble;
        valid = epoch->valuedouble == event->epoch && sequence->valuedouble == event->sequence;
    }
    cJSON_Delete(root);
    return valid;
}

static void hybrid_dispatch_pending(hybrid_context_t *context)
{
    while (context->pending_count > 0 && atomic_load(&context->ready) && !atomic_load(&context->fault))
    {
        size_t index;
        for (index = 0; index < context->pending_count; index++)
        {
            if (context->pending[index].sequence == context->expected_sequence)
            {
                break;
            }
        }
        if (index == context->pending_count)
        {
            break;
        }
        hybrid_event_t event = context->pending[index];
        context->pending[index] = context->pending[--context->pending_count];
        context->expected_sequence++;
        context->last_progress = xTaskGetTickCount();
        if (event.kind == HYBRID_TEXT && context->callbacks.on_message_callback)
        {
            context->callbacks.on_message_callback(context->owner, NULL, 0,
                                                   (const char *)event.data, event.size);
        }
        else if (event.kind == HYBRID_BINARY && context->callbacks.on_binary_callback)
        {
            context->callbacks.on_binary_callback(context->owner, event.data + 12, event.size - 12);
        }
        free(event.data);
    }
}

static void hybrid_worker(void *argument)
{
    hybrid_context_t *context = argument;
    for (;;)
    {
        hybrid_event_t event = {0};
        bool received = xQueueReceive(context->queue, &event, pdMS_TO_TICKS(250)) == pdTRUE;
        if (received && event.kind == HYBRID_STOP)
        {
            break;
        }
        if (received && !atomic_load(&context->fault))
        {
            if (event.kind == HYBRID_DISCONNECTED)
            {
                atomic_store(&context->fault, true);
            }
            else if (event.kind == HYBRID_MQTT_CONNECTED)
            {
                context->mqtt_ready = true;
            }
            else if (event.kind == HYBRID_WS_CONNECTED)
            {
                context->ws_ready = true;
            }
            else if (event.kind == HYBRID_BINARY && event.size == 8 &&
                     memcmp(event.data, "XZ00", 4) == 0 && atomic_load(&context->epoch) == 0)
            {
                atomic_store(&context->epoch, hybrid_read_u32(event.data + 4));
                context->expected_sequence = 1;
            }
            else if (event.kind == HYBRID_BINARY || event.kind == HYBRID_TEXT)
            {
                if (!hybrid_parse_sequence(&event))
                {
                    atomic_store(&context->fault, true);
                }
                else if (event.epoch == atomic_load(&context->epoch) &&
                         event.sequence >= context->expected_sequence)
                {
                    bool duplicate = false;
                    for (size_t index = 0; index < context->pending_count; index++)
                    {
                        duplicate |= context->pending[index].sequence == event.sequence;
                    }
                    if (!duplicate && context->pending_count < HYBRID_QUEUE_SIZE)
                    {
                        if (context->pending_count == 0)
                        {
                            context->last_progress = xTaskGetTickCount();
                        }
                        context->pending[context->pending_count++] = event;
                        event.data = NULL;
                    }
                    else if (!duplicate)
                    {
                        atomic_store(&context->fault, true);
                    }
                }
            }
        }
        free(event.data);
        if (!atomic_load(&context->fault) && context->mqtt_ready && context->ws_ready &&
            atomic_load(&context->epoch) != 0 && !atomic_load(&context->ready))
        {
            atomic_store(&context->ready, true);
            if (context->callbacks.on_connected_callback)
            {
                context->callbacks.on_connected_callback(context->owner);
            }
        }
        hybrid_dispatch_pending(context);
        if ((context->pending_count > 0 &&
             xTaskGetTickCount() - context->last_progress > pdMS_TO_TICKS(HYBRID_GAP_TIMEOUT_MS)) ||
            (!atomic_load(&context->ready) && !context->reported_fault &&
             xTaskGetTickCount() - context->started_at > pdMS_TO_TICKS(30000)))
        {
            atomic_store(&context->fault, true);
        }
        if (atomic_load(&context->fault) && !context->reported_fault)
        {
            context->reported_fault = true;
            bool was_ready = atomic_exchange(&context->ready, false);
            hybrid_clear_pending(context);
            if (was_ready && context->callbacks.on_disconnected_callback)
            {
                context->callbacks.on_disconnected_callback(context->owner);
            }
            if (context->callbacks.on_error_callback)
            {
                context->callbacks.on_error_callback(context->owner, ESP_FAIL);
            }
        }
    }
    hybrid_clear_pending(context);
    xSemaphoreGive(context->exited);
#if CONFIG_SPIRAM
    /* 由停止方删除 PSRAM 栈任务，避免自删时额外创建内部 RAM 清理任务。 */
    vTaskSuspend(NULL);
#else
    vTaskDelete(NULL);
#endif
}

void esp_xiaozhi_hybrid_stop(esp_xiaozhi_hybrid_handle_t handle)
{
    hybrid_context_t *context = (hybrid_context_t *)handle;
    if (context == NULL)
    {
        return;
    }
    atomic_store(&context->fault, true);
    atomic_store(&context->ready, false);
    esp_xiaozhi_hybrid_stop_video(handle);
    if (context->websocket)
    {
        esp_xiaozhi_websocket_stop(context->websocket);
        esp_xiaozhi_websocket_deinit(context->websocket);
    }
    if (context->mqtt)
    {
        esp_xiaozhi_mqtt_stop(context->mqtt);
        esp_xiaozhi_mqtt_deinit(context->mqtt);
    }
    hybrid_event_t stop = {.kind = HYBRID_STOP};
    xQueueSend(context->queue, &stop, portMAX_DELAY);
    xSemaphoreTake(context->exited, portMAX_DELAY);
#if CONFIG_SPIRAM
    vTaskDeleteWithCaps(context->worker);
#endif
    hybrid_event_t event;
    while (xQueueReceive(context->queue, &event, 0) == pdTRUE)
    {
        free(event.data);
    }
    vQueueDelete(context->queue);
    vSemaphoreDelete(context->exited);
    vSemaphoreDelete(context->send_mutex);
    vSemaphoreDelete(context->video_mutex);
    vSemaphoreDelete(context->video_opened);
    free(context);
}

esp_err_t esp_xiaozhi_hybrid_start(esp_xiaozhi_hybrid_handle_t *handle,
                                  esp_xiaozhi_transport_handle_t owner,
                                  const esp_xiaozhi_transport_callbacks_t *callbacks)
{
    if (handle == NULL || callbacks == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }
    *handle = 0;
    hybrid_context_t *context = calloc(1, sizeof(*context));
    if (context == NULL)
    {
        return ESP_ERR_NO_MEM;
    }
    context->owner = owner;
    atomic_init(&context->fault, false);
    atomic_init(&context->ready, false);
    atomic_init(&context->epoch, 0);
    atomic_init(&context->video_ready, false);
    context->callbacks = *callbacks;
    context->queue = xQueueCreate(HYBRID_QUEUE_SIZE, sizeof(hybrid_event_t));
    context->exited = xSemaphoreCreateBinary();
    context->send_mutex = xSemaphoreCreateMutex();
    context->video_mutex = xSemaphoreCreateMutex();
    context->video_opened = xSemaphoreCreateBinary();
    context->started_at = xTaskGetTickCount();
    if (context->queue == NULL || context->exited == NULL || context->send_mutex == NULL ||
        context->video_mutex == NULL || context->video_opened == NULL ||
#if CONFIG_SPIRAM
        /* 排序任务只做普通协议处理，PSRAM 栈为第二条 WSS 释放 4 KB 内部 DMA 余量。 */
        xTaskCreateWithCaps(hybrid_worker, "xiaozhi_hybrid", 4096, context, 5,
                            &context->worker, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
#else
        xTaskCreate(hybrid_worker, "xiaozhi_hybrid", 4096, context, 5, &context->worker) != pdPASS)
#endif
    {
        if (context->queue)
        {
            vQueueDelete(context->queue);
        }
        if (context->exited)
        {
            vSemaphoreDelete(context->exited);
        }
        if (context->send_mutex)
        {
            vSemaphoreDelete(context->send_mutex);
        }
        if (context->video_mutex) vSemaphoreDelete(context->video_mutex);
        if (context->video_opened) vSemaphoreDelete(context->video_opened);
        free(context);
        return ESP_ERR_NO_MEM;
    }
    esp_xiaozhi_transport_callbacks_t mqtt_callbacks = {
        .on_connected_callback = hybrid_mqtt_connected,
        .on_disconnected_callback = hybrid_disconnected,
        .on_message_callback = hybrid_message,
        .on_error_callback = hybrid_error,
    };
    esp_xiaozhi_transport_callbacks_t ws_callbacks = {
        .on_connected_callback = hybrid_ws_connected,
        .on_disconnected_callback = hybrid_disconnected,
        .on_message_callback = hybrid_reject_ws_text,
        .on_binary_callback = hybrid_audio,
        .on_error_callback = hybrid_error,
    };
    esp_err_t error = esp_xiaozhi_mqtt_init(&context->mqtt);
    if (error == ESP_OK)
    {
        error = esp_xiaozhi_mqtt_set_callbacks(context->mqtt, (esp_xiaozhi_transport_handle_t)context, &mqtt_callbacks);
    }
    if (error == ESP_OK)
    {
        error = esp_xiaozhi_mqtt_start(context->mqtt, true);
    }
    if (error == ESP_OK)
    {
        error = esp_xiaozhi_websocket_init(&context->websocket);
    }
    if (error == ESP_OK)
    {
        error = esp_xiaozhi_websocket_set_callbacks(context->websocket, (esp_xiaozhi_transport_handle_t)context, &ws_callbacks);
    }
    if (error == ESP_OK)
    {
        error = esp_xiaozhi_websocket_start(context->websocket);
    }
    if (error != ESP_OK)
    {
        esp_xiaozhi_hybrid_stop((esp_xiaozhi_hybrid_handle_t)context);
        return error;
    }
    *handle = (esp_xiaozhi_hybrid_handle_t)context;
    return ESP_OK;
}

esp_err_t esp_xiaozhi_hybrid_send_text(esp_xiaozhi_hybrid_handle_t handle, const char *text)
{
    hybrid_context_t *context = (hybrid_context_t *)handle;
    if (context == NULL || text == NULL || !atomic_load(&context->ready) || atomic_load(&context->fault))
    {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(context->send_mutex, pdMS_TO_TICKS(1000)) != pdTRUE)
    {
        return ESP_ERR_TIMEOUT;
    }
    cJSON *root = cJSON_Parse(text);
    esp_err_t error = ESP_ERR_INVALID_ARG;
    if (cJSON_IsObject(root))
    {
        cJSON_DeleteItemFromObject(root, "hybrid_epoch");
        cJSON_DeleteItemFromObject(root, "hybrid_seq");
        cJSON_AddNumberToObject(root, "hybrid_epoch", atomic_load(&context->epoch));
        cJSON_AddNumberToObject(root, "hybrid_seq", ++context->uplink_sequence);
        char *message = cJSON_PrintUnformatted(root);
        error = message ? esp_xiaozhi_mqtt_send_text(context->mqtt, message) : ESP_ERR_NO_MEM;
        cJSON_free(message);
    }
    cJSON_Delete(root);
    if (error != ESP_OK)
    {
        atomic_store(&context->fault, true);
    }
    xSemaphoreGive(context->send_mutex);
    return error;
}

static esp_err_t hybrid_video_disconnected(esp_xiaozhi_transport_handle_t handle)
{
    hybrid_context_t *context = (hybrid_context_t *)handle;
    atomic_store(&context->video_ready, false);
    xSemaphoreGive(context->video_opened);
    return ESP_OK;
}

static esp_err_t hybrid_video_error(esp_xiaozhi_transport_handle_t handle, esp_err_t error)
{
    (void)error;
    return hybrid_video_disconnected(handle);
}

static esp_err_t hybrid_video_marker(esp_xiaozhi_transport_handle_t handle,
                                const uint8_t *data, size_t size)
{
    hybrid_context_t *context = (hybrid_context_t *)handle;
    bool valid = size == 8 && memcmp(data, "XZV0", 4) == 0 &&
                 hybrid_read_u32(data + 4) == atomic_load(&context->epoch);
    atomic_store(&context->video_ready, valid);
    xSemaphoreGive(context->video_opened);
    return valid ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static void hybrid_video_close(hybrid_context_t *context)
{
    atomic_store(&context->video_ready, false);
    if (context->video != 0)
    {
        esp_xiaozhi_websocket_stop(context->video);
        esp_xiaozhi_websocket_deinit(context->video);
        context->video = 0;
    }
    while (xSemaphoreTake(context->video_opened, 0) == pdTRUE) {}
}

esp_err_t esp_xiaozhi_hybrid_start_video(esp_xiaozhi_hybrid_handle_t handle)
{
    hybrid_context_t *context = (hybrid_context_t *)handle;
    if (context == NULL || !atomic_load(&context->ready) || atomic_load(&context->fault))
    {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(context->video_mutex, portMAX_DELAY);
    hybrid_video_close(context);
    esp_xiaozhi_transport_callbacks_t callbacks = {
        .on_disconnected_callback = hybrid_video_disconnected,
        .on_binary_callback = hybrid_video_marker,
        .on_error_callback = hybrid_video_error,
    };
    esp_err_t error = esp_xiaozhi_websocket_init(&context->video);
    if (error == ESP_OK)
    {
        error = esp_xiaozhi_websocket_set_callbacks(context->video,
                    (esp_xiaozhi_transport_handle_t)context, &callbacks);
    }
    if (error == ESP_OK)
    {
        error = esp_xiaozhi_websocket_start_video(context->video, atomic_load(&context->epoch));
    }
    if (error == ESP_OK && xSemaphoreTake(context->video_opened, pdMS_TO_TICKS(10000)) != pdTRUE)
    {
        error = ESP_ERR_TIMEOUT;
    }
    if (error == ESP_OK && (!atomic_load(&context->video_ready) ||
        !atomic_load(&context->ready) || atomic_load(&context->fault)))
    {
        error = ESP_ERR_INVALID_STATE;
    }
    if (error != ESP_OK) hybrid_video_close(context);
    xSemaphoreGive(context->video_mutex);
    return error;
}

void esp_xiaozhi_hybrid_stop_video(esp_xiaozhi_hybrid_handle_t handle)
{
    hybrid_context_t *context = (hybrid_context_t *)handle;
    if (context == NULL) return;
    xSemaphoreTake(context->video_mutex, portMAX_DELAY);
    hybrid_video_close(context);
    xSemaphoreGive(context->video_mutex);
}

esp_err_t esp_xiaozhi_hybrid_send_video(esp_xiaozhi_hybrid_handle_t handle,
                                       const uint8_t *data, size_t size)
{
    hybrid_context_t *context = (hybrid_context_t *)handle;
    if (context == NULL || data == NULL || size <= 12 || size > 4084 || memcmp(data, "MJF0", 4) != 0)
    {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(context->video_mutex, pdMS_TO_TICKS(1000)) != pdTRUE)
    {
        return ESP_ERR_TIMEOUT;
    }
    /* JPEG 使用独立连接和锁，不占用 MQTT/音频的有序序号。 */
    esp_err_t error = atomic_load(&context->video_ready) && atomic_load(&context->ready) &&
                      !atomic_load(&context->fault) ?
                      esp_xiaozhi_websocket_send_binary(context->video, data, size) : ESP_ERR_INVALID_STATE;
    if (error != ESP_OK) atomic_store(&context->video_ready, false);
    xSemaphoreGive(context->video_mutex);
    return error;
}

esp_err_t esp_xiaozhi_hybrid_send_binary(esp_xiaozhi_hybrid_handle_t handle,
                                       const uint8_t *data, size_t size)
{
    hybrid_context_t *context = (hybrid_context_t *)handle;
    if (context == NULL || !atomic_load(&context->ready) || atomic_load(&context->fault))
    {
        return ESP_ERR_INVALID_STATE;
    }
    if (data == NULL || size == 0 || size > 4084)
    {
        return ESP_ERR_INVALID_ARG;
    }
#if CONFIG_ESP_XIAOZHI_SEND_TRACE
    int64_t lock_started = esp_timer_get_time();
#endif
    if (xSemaphoreTake(context->send_mutex, pdMS_TO_TICKS(1000)) != pdTRUE)
    {
        return ESP_ERR_TIMEOUT;
    }
#if CONFIG_ESP_XIAOZHI_SEND_TRACE
    int64_t send_started = esp_timer_get_time();
#endif
    uint8_t *frame = malloc(size + 12);
    esp_err_t error = ESP_ERR_NO_MEM;
    if (frame != NULL)
    {
        memcpy(frame, "XZ01", 4);
        hybrid_write_u32(frame + 4, atomic_load(&context->epoch));
        hybrid_write_u32(frame + 8, ++context->uplink_sequence);
        memcpy(frame + 12, data, size);
        error = esp_xiaozhi_websocket_send_binary(context->websocket, frame, size + 12);
        free(frame);
    }
    if (error != ESP_OK)
    {
        atomic_store(&context->fault, true);
    }
    xSemaphoreGive(context->send_mutex);
#if CONFIG_ESP_XIAOZHI_SEND_TRACE
    esp_xiaozhi_send_trace_hybrid(data, size, (uint32_t)(send_started - lock_started),
                                 (uint32_t)(esp_timer_get_time() - send_started), error != ESP_OK);
#endif
    return error;
}
