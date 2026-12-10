#include "Desk_Companion_voice_memory.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include <stdatomic.h>

static atomic_bool s_failure_hook_registered;
static atomic_uint s_failed_count;
static atomic_uint s_failed_caps;
static atomic_size_t s_failed_size;

/* 分配器回调不记录日志、不申请内存、不拿锁；在后续任务阶段统一报告。 */
static void voice_allocation_failed(size_t size, uint32_t caps, const char *function)
{
    (void)function;
    atomic_store(&s_failed_size, size);
    atomic_store(&s_failed_caps, caps);
    atomic_fetch_add(&s_failed_count, 1);
}

void *desk_companion_voice_buffer_alloc(size_t size)
{
    return heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

bool desk_companion_voice_task_create(void (*entry)(void *), const char *name,
                                      size_t stack_size, unsigned priority, void **handle)
{
    return desk_companion_voice_task_create_on_core(entry, name, stack_size, priority, 1, handle);
}

bool desk_companion_voice_task_create_on_core(void (*entry)(void *), const char *name,
                                              size_t stack_size, unsigned priority,
                                              int core_id, void **handle)
{
    if (entry == NULL || name == NULL || stack_size == 0 || handle == NULL ||
        priority == 0 || priority >= configMAX_PRIORITIES || core_id < -1 || core_id >= configNUM_CORES)
    {
        return false;
    }
    *handle = NULL;
    TaskHandle_t task = NULL;
    /* WakeNet/Opus 不写 Flash；初始化和云端配置仍在内部栈的启动任务执行。 */
    BaseType_t result = xTaskCreatePinnedToCoreWithCaps(entry, name, stack_size,
        NULL, priority, &task, core_id == -1 ? tskNO_AFFINITY : core_id,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (result != pdPASS)
    {
        ESP_LOGE("desk_memory", "Audio task allocation failed: %s stack=%u (PSRAM)",
                 name, (unsigned)stack_size);
        desk_companion_voice_memory_log("audio_task_alloc_failed");
        return false;
    }
    *handle = task;
    ESP_LOGI("desk_memory", "Audio task created: %s stack=%u priority=%u core=%d (PSRAM)",
             name, (unsigned)stack_size, priority, core_id);
    return true;
}

void desk_companion_voice_task_delete(void *handle)
{
    if (handle != NULL)
    {
        /* 必须配套 WithCaps 删除，普通 vTaskDelete 不会释放这里的静态栈/TCB。 */
        vTaskDeleteWithCaps((TaskHandle_t)handle);
    }
}

void desk_companion_voice_memory_log(const char *stage)
{
    if (!atomic_exchange(&s_failure_hook_registered, true))
    {
        heap_caps_register_failed_alloc_callback(voice_allocation_failed);
    }
    unsigned failures = atomic_exchange(&s_failed_count, 0);
    if (failures != 0)
    {
        ESP_LOGW("desk_memory", "%s: allocation failures=%u latest size=%u caps=0x%08x",
                 stage, failures, (unsigned)atomic_load(&s_failed_size),
                 atomic_load(&s_failed_caps));
    }
    const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const uint32_t external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    const uint32_t dma = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
#ifdef CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC
    const char *tls_memory = "PSRAM";
#else
    const char *tls_memory = "non-PSRAM";
#endif
    ESP_LOGI("desk_memory", "%s: internal free=%u largest=%u; PSRAM free=%u largest=%u; TLS=%s; DMA free=%u largest=%u",
             stage, (unsigned)heap_caps_get_free_size(internal),
             (unsigned)heap_caps_get_largest_free_block(internal),
             (unsigned)heap_caps_get_free_size(external),
             (unsigned)heap_caps_get_largest_free_block(external), tls_memory,
             (unsigned)heap_caps_get_free_size(dma),
             (unsigned)heap_caps_get_largest_free_block(dma));
}
