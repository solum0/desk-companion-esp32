#ifndef DESK_COMPANION_REMINDER_MODEL_H
#define DESK_COMPANION_REMINDER_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DESK_REMINDER_CAPACITY 16
#define DESK_REMINDER_TEXT_SIZE 160
#define DESK_REMINDER_TIME_MIN INT64_C(1735689600) /* 2025-01-01 UTC。 */
#define DESK_REMINDER_TIME_MAX INT64_C(4102444800) /* 2100-01-01 UTC。 */
#define DESK_REMINDER_CATCHUP_SECONDS 600

typedef enum
{
    DESK_REMINDER_ONCE,
    DESK_REMINDER_DAILY,
    DESK_REMINDER_WEEKLY,
} desk_reminder_repeat_t;

typedef enum
{
    DESK_REMINDER_EMPTY,
    DESK_REMINDER_ACTIVE,
    DESK_REMINDER_PENDING,
    DESK_REMINDER_COMPLETED,
    DESK_REMINDER_MISSED,
} desk_reminder_state_t;

typedef struct
{
    int64_t next_fire;
    int64_t snooze_until;
    uint32_t id;
    uint32_t local_second;
    uint8_t repeat;
    uint8_t weekdays; /* 周一 bit0，周日 bit6。 */
    uint8_t state;
    uint8_t alarm;
    char text[DESK_REMINDER_TEXT_SIZE];
} desk_reminder_item_t;

typedef struct
{
    uint32_t version;
    uint32_t next_id;
    desk_reminder_item_t items[DESK_REMINDER_CAPACITY];
} desk_reminder_store_t;

/* 纯业务模型，无 RTOS、NVS、MCP 和设备依赖；时间按北京时间 UTC+8。 */
void desk_reminder_model_init(desk_reminder_store_t *store);
bool desk_reminder_model_valid(const desk_reminder_store_t *store);
bool desk_reminder_parse_local(const char *text, int64_t *timestamp);
bool desk_reminder_format_local(int64_t timestamp, char *text, size_t size);
int64_t desk_reminder_next_repeat(int64_t after, uint32_t local_second, uint8_t weekdays);
int desk_reminder_model_set(desk_reminder_store_t *store, desk_reminder_item_t *item, int64_t now);
bool desk_reminder_model_poll(desk_reminder_store_t *store, int64_t now);
bool desk_reminder_model_ack(desk_reminder_item_t *item, int64_t now);

#endif
