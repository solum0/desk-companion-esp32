#ifndef DESK_COMPANION_REMINDER_H
#define DESK_COMPANION_REMINDER_H

#include "desk_companion_reminder_model.h"
#include "Desk_Companion_status.h"

typedef void (*desk_reminder_notify_t)(void);

typedef enum
{
    DESK_REMINDER_SET,
    DESK_REMINDER_DELETE,
    DESK_REMINDER_SNOOZE,
    DESK_REMINDER_ACK,
} desk_reminder_action_t;

desk_companion_status_t desk_reminder_start(desk_reminder_notify_t notify);
desk_companion_status_t desk_reminder_stop(void);
void desk_reminder_network_changed(bool ready);
int64_t desk_reminder_now(void);
/* 同步提交给内部栈工作任务，成功表示已提交 NVS；调用方不得持有图形/音频锁。 */
desk_companion_status_t desk_reminder_execute(desk_reminder_action_t action,
    desk_reminder_item_t *item, uint32_t delay_seconds);
desk_companion_status_t desk_reminder_snapshot(desk_reminder_store_t *store);
bool desk_reminder_take_pending(desk_reminder_item_t *item);
/* 取出提醒后业务准入发生变化时归还领取权，不修改提醒或写 NVS。 */
void desk_reminder_release_pending(uint32_t id);
bool desk_reminder_pending_current(uint32_t id);

#endif
