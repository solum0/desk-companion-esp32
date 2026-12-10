#ifndef DESK_COMPANION_VOICE_MEMORY_H
#define DESK_COMPANION_VOICE_MEMORY_H
#include <stdbool.h>
#include <stddef.h>
/* Middleware 的 ESP32 PSRAM 分配 port，返回缓冲区可用标准 free() 释放。 */
void *desk_companion_voice_buffer_alloc(size_t size);
/* 音频工作任务：栈放 PSRAM，TCB 留内部 RAM；不允许在此任务中执行 Flash/NVS 写入。 */
bool desk_companion_voice_task_create(void (*entry)(void *), const char *name,
                                      size_t stack_size, unsigned priority, void **handle);
/* core_id=-1 不绑定核心；平台 port 负责映射调度配置，不向 Middleware 暴露 Vendor 类型。 */
bool desk_companion_voice_task_create_on_core(void (*entry)(void *), const char *name,
                                              size_t stack_size, unsigned priority,
                                              int core_id, void **handle);
/* 由控制任务在工作任务报告完成后调用，成对释放 PSRAM 栈与内部 TCB。 */
void desk_companion_voice_task_delete(void *handle);
/* 私有平台诊断：仅记录容量，不输出网络凭据或协议数据。 */
void desk_companion_voice_memory_log(const char *stage);
#endif
