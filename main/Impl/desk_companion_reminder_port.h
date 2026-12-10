#ifndef DESK_COMPANION_REMINDER_PORT_H
#define DESK_COMPANION_REMINDER_PORT_H

#include <stddef.h>
#include <stdint.h>
#include "Desk_Companion_status.h"

/* 平台时间/存储移植端，不依赖提醒业务结构；只有内部栈工作任务执行 Flash I/O。 */
desk_companion_status_t desk_reminder_port_init(void);
void desk_reminder_port_deinit(void);
desk_companion_status_t desk_reminder_port_sync_start(void);
int64_t desk_reminder_port_now(void);
desk_companion_status_t desk_reminder_port_load(void *data, size_t size);
desk_companion_status_t desk_reminder_port_save(const void *data, size_t size);

#endif
