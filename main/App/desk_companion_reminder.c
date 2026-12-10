#include "desk_companion_reminder.h"
#include "desk_companion_reminder_port.h"
#include <stdatomic.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "desk_reminder";
static desk_reminder_store_t s_store;
static desk_reminder_store_t s_work;
static bool s_claimed[DESK_REMINDER_CAPACITY];
static SemaphoreHandle_t s_lock;
static SemaphoreHandle_t s_submit_lock;
static SemaphoreHandle_t s_reply;
static QueueHandle_t s_commands;
static TaskHandle_t s_task;
static desk_reminder_notify_t s_notify;
static atomic_bool s_network_ready;
static atomic_bool s_network_changed;
static desk_companion_status_t s_storage_status;
static bool s_stop_requested;

typedef struct
{
    bool stop;
    desk_reminder_action_t action;
    desk_reminder_item_t item;
    uint32_t delay_seconds;
    desk_companion_status_t status;
} reminder_command_t;

/* 所有提交串行化，完成之前不复用命令缓冲，也不借用 MCP 回调的栈内存。 */
static reminder_command_t s_command;

static desk_companion_status_t reminder_apply(reminder_command_t *command, int64_t now)
{
    if (s_storage_status != DESK_COMPANION_STATUS_OK)
    {
        return s_storage_status;
    }
    if (command->action == DESK_REMINDER_SET)
    {
        if (command->delay_seconds != 0)
        {
            command->item.next_fire = now + command->delay_seconds;
        }
        int slot = desk_reminder_model_set(&s_work, &command->item, now);
        return slot >= 0 ? DESK_COMPANION_STATUS_OK : slot == -2 ? DESK_COMPANION_STATUS_NOT_FOUND :
               slot == -3 ? DESK_COMPANION_STATUS_NO_MEMORY : DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    for (size_t i = 0; i < DESK_REMINDER_CAPACITY; ++i)
    {
        desk_reminder_item_t *item = &s_work.items[i];
        if (item->id != command->item.id || item->state == DESK_REMINDER_EMPTY)
        {
            continue;
        }
        if (command->action == DESK_REMINDER_DELETE)
        {
            memset(item, 0, sizeof(*item));
        }
        else if (command->action == DESK_REMINDER_ACK)
        {
            if (!desk_reminder_model_ack(item, now))
            {
                return DESK_COMPANION_STATUS_INVALID_STATE;
            }
        }
        else if (command->action == DESK_REMINDER_SNOOZE)
        {
            if (item->state != DESK_REMINDER_PENDING && item->state != DESK_REMINDER_ACTIVE)
            {
                return DESK_COMPANION_STATUS_INVALID_STATE;
            }
            if (now < DESK_REMINDER_TIME_MIN || now >= DESK_REMINDER_TIME_MAX || command->delay_seconds == 0 ||
                command->delay_seconds > 86400 || now + command->delay_seconds >= DESK_REMINDER_TIME_MAX)
            {
                return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
            }
            item->snooze_until = now + command->delay_seconds;
            item->state = DESK_REMINDER_ACTIVE;
        }
        else
        {
            return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
        }
        command->item = *item;
        return DESK_COMPANION_STATUS_OK;
    }
    return DESK_COMPANION_STATUS_NOT_FOUND;
}

static void reminder_publish(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (size_t i = 0; i < DESK_REMINDER_CAPACITY; ++i)
    {
        if (memcmp(&s_store.items[i], &s_work.items[i], sizeof(s_work.items[i])) != 0)
        {
            s_claimed[i] = false;
        }
    }
    s_store = s_work;
    xSemaphoreGive(s_lock);
}

static void reminder_task(void *argument)
{
    (void)argument;
    s_storage_status = desk_reminder_port_init();
    if (s_storage_status == DESK_COMPANION_STATUS_OK)
    {
        s_storage_status = desk_reminder_port_load(&s_work, sizeof(s_work));
        if (s_storage_status == DESK_COMPANION_STATUS_NOT_FOUND)
        {
            desk_reminder_model_init(&s_work);
            s_storage_status = DESK_COMPANION_STATUS_OK;
        }
        else if (s_storage_status == DESK_COMPANION_STATUS_OK && !desk_reminder_model_valid(&s_work))
        {
            s_storage_status = DESK_COMPANION_STATUS_IO;
        }
        if (s_storage_status == DESK_COMPANION_STATUS_OK)
        {
            /* 重启后重新评估未完成提醒：只补响十分钟以内的到期事件。 */
            for (size_t i = 0; i < DESK_REMINDER_CAPACITY; ++i)
            {
                if (s_work.items[i].state == DESK_REMINDER_PENDING)
                {
                    s_work.items[i].state = DESK_REMINDER_ACTIVE;
                }
            }
            reminder_publish();
        }
    }
    if (s_storage_status != DESK_COMPANION_STATUS_OK)
    {
        ESP_LOGE(TAG, "Reminder storage unavailable; existing data preserved");
    }
    /* 启动方等待载入完成，避免首次 MCP 查询看到空快照。 */
    xSemaphoreGive(s_reply);
    bool sync_retry = false;
    for (;;)
    {
        if (atomic_exchange(&s_network_changed, false))
        {
            sync_retry = atomic_load(&s_network_ready);
        }
        if (sync_retry && atomic_load(&s_network_ready))
        {
            sync_retry = desk_reminder_port_sync_start() != DESK_COMPANION_STATUS_OK;
        }
        reminder_command_t *command = NULL;
        if (xQueueReceive(s_commands, &command, pdMS_TO_TICKS(1000)) == pdTRUE)
        {
            if (command->stop)
            {
                desk_reminder_port_deinit();
                xSemaphoreGive(s_reply);
                /* 在调用方删除任务之前，不再访问服务或回调。 */
                vTaskSuspend(NULL);
            }
            s_work = s_store;
            command->status = reminder_apply(command, desk_reminder_port_now());
            if (command->status == DESK_COMPANION_STATUS_OK)
            {
                command->status = desk_reminder_port_save(&s_work, sizeof(s_work));
                if (command->status == DESK_COMPANION_STATUS_OK)
                {
                    reminder_publish();
                }
            }
            xSemaphoreGive(s_reply);
        }
        if (s_storage_status == DESK_COMPANION_STATUS_OK)
        {
            s_work = s_store;
            if (desk_reminder_model_poll(&s_work, desk_reminder_port_now()))
            {
                if (desk_reminder_port_save(&s_work, sizeof(s_work)) == DESK_COMPANION_STATUS_OK)
                {
                    reminder_publish();
                }
            }
            bool pending = false;
            xSemaphoreTake(s_lock, portMAX_DELAY);
            for (size_t i = 0; i < DESK_REMINDER_CAPACITY; ++i)
            {
                pending |= s_store.items[i].state == DESK_REMINDER_PENDING && !s_claimed[i];
            }
            xSemaphoreGive(s_lock);
            if (pending && s_notify != NULL)
            {
                s_notify();
            }
        }
    }
}

desk_companion_status_t desk_reminder_start(desk_reminder_notify_t notify)
{
    if (s_task != NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    desk_reminder_model_init(&s_store);
    memset(s_claimed, 0, sizeof(s_claimed));
    s_notify = notify;
    s_stop_requested = false;
    atomic_store(&s_network_ready, false);
    atomic_store(&s_network_changed, false);
    s_lock = xSemaphoreCreateMutex();
    s_submit_lock = xSemaphoreCreateMutex();
    s_reply = xSemaphoreCreateBinary();
    s_commands = xQueueCreate(1, sizeof(reminder_command_t *));
    if (s_lock == NULL || s_submit_lock == NULL || s_reply == NULL || s_commands == NULL ||
        xTaskCreate(reminder_task, "reminder_store", 4096, NULL, 3, &s_task) != pdPASS)
    {
        desk_reminder_stop();
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    xSemaphoreTake(s_reply, portMAX_DELAY);
    return DESK_COMPANION_STATUS_OK;
}

desk_companion_status_t desk_reminder_stop(void)
{
    if (s_task != NULL)
    {
        xSemaphoreTake(s_submit_lock, portMAX_DELAY);
        if (!s_stop_requested)
        {
            s_stop_requested = true;
            s_command.stop = true;
            reminder_command_t *command = &s_command;
            xQueueSend(s_commands, &command, portMAX_DELAY);
        }
        if (xSemaphoreTake(s_reply, pdMS_TO_TICKS(10000)) != pdTRUE)
        {
            xSemaphoreGive(s_submit_lock);
            return DESK_COMPANION_STATUS_TIMEOUT;
        }
        vTaskDelete(s_task);
        s_task = NULL;
        xSemaphoreGive(s_submit_lock);
    }
    if (s_commands != NULL)
    {
        vQueueDelete(s_commands);
    }
    if (s_reply != NULL)
    {
        vSemaphoreDelete(s_reply);
    }
    if (s_lock != NULL)
    {
        vSemaphoreDelete(s_lock);
    }
    if (s_submit_lock != NULL)
    {
        vSemaphoreDelete(s_submit_lock);
    }
    s_commands = NULL;
    s_lock = s_submit_lock = s_reply = NULL;
    return DESK_COMPANION_STATUS_OK;
}

void desk_reminder_network_changed(bool ready)
{
    atomic_store(&s_network_ready, ready);
    atomic_store(&s_network_changed, true);
}

int64_t desk_reminder_now(void)
{
    return desk_reminder_port_now();
}

desk_companion_status_t desk_reminder_execute(desk_reminder_action_t action,
    desk_reminder_item_t *item, uint32_t delay_seconds)
{
    if (s_task == NULL || item == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    xSemaphoreTake(s_submit_lock, portMAX_DELAY);
    if (s_stop_requested)
    {
        xSemaphoreGive(s_submit_lock);
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    s_command = (reminder_command_t){.action = action, .item = *item, .delay_seconds = delay_seconds};
    reminder_command_t *command = &s_command;
    xQueueSend(s_commands, &command, portMAX_DELAY);
    xSemaphoreTake(s_reply, portMAX_DELAY);
    desk_companion_status_t status = command->status;
    if (status == DESK_COMPANION_STATUS_OK)
    {
        *item = command->item;
    }
    xSemaphoreGive(s_submit_lock);
    return status;
}

desk_companion_status_t desk_reminder_snapshot(desk_reminder_store_t *store)
{
    if (s_task == NULL || store == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *store = s_store;
    xSemaphoreGive(s_lock);
    return s_storage_status;
}

bool desk_reminder_take_pending(desk_reminder_item_t *item)
{
    if (s_task == NULL || item == NULL || desk_reminder_now() < DESK_REMINDER_TIME_MIN)
    {
        return false;
    }
    bool found = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int selected = -1;
    int64_t first = INT64_MAX;
    for (int i = 0; i < DESK_REMINDER_CAPACITY; ++i)
    {
        const desk_reminder_item_t *candidate = &s_store.items[i];
        int64_t due = candidate->snooze_until != 0 ? candidate->snooze_until : candidate->next_fire;
        if (candidate->state == DESK_REMINDER_PENDING && !s_claimed[i] && due <= desk_reminder_now() && due < first)
        {
            selected = i;
            first = due;
        }
    }
    if (selected >= 0)
    {
        *item = s_store.items[selected];
        s_claimed[selected] = true;
        found = true;
    }
    xSemaphoreGive(s_lock);
    return found;
}

void desk_reminder_release_pending(uint32_t id)
{
    if (s_task == NULL)
    {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < DESK_REMINDER_CAPACITY; ++i)
    {
        if (s_store.items[i].id == id && s_store.items[i].state == DESK_REMINDER_PENDING)
        {
            s_claimed[i] = false;
            break;
        }
    }
    xSemaphoreGive(s_lock);
}

bool desk_reminder_pending_current(uint32_t id)
{
    if (s_task == NULL)
    {
        return false;
    }
    bool current = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (size_t i = 0; i < DESK_REMINDER_CAPACITY; ++i)
    {
        current |= s_store.items[i].id == id && s_store.items[i].state == DESK_REMINDER_PENDING;
    }
    xSemaphoreGive(s_lock);
    return current;
}
