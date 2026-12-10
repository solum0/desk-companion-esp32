#include "desk_companion_reminder_model.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

#define REMINDER_STORE_VERSION 1
#define LOCAL_OFFSET 28800
#define DAY_SECONDS 86400

void desk_reminder_model_init(desk_reminder_store_t *store)
{
    memset(store, 0, sizeof(*store));
    store->version = REMINDER_STORE_VERSION;
    store->next_id = 1;
}

bool desk_reminder_model_valid(const desk_reminder_store_t *store)
{
    if (store->version != REMINDER_STORE_VERSION || store->next_id == 0)
    {
        return false;
    }
    for (size_t i = 0; i < DESK_REMINDER_CAPACITY; ++i)
    {
        const desk_reminder_item_t *item = &store->items[i];
        if (item->state == DESK_REMINDER_EMPTY)
        {
            continue;
        }
        if (item->id == 0 || item->id >= store->next_id || item->alarm > 1 ||
            item->state > DESK_REMINDER_MISSED || item->repeat > DESK_REMINDER_WEEKLY ||
            item->next_fire < DESK_REMINDER_TIME_MIN || item->next_fire >= DESK_REMINDER_TIME_MAX ||
            item->local_second >= DAY_SECONDS || item->weekdays > 127 ||
            (item->repeat != DESK_REMINDER_ONCE && item->weekdays == 0) ||
            (item->snooze_until != 0 && (item->snooze_until < DESK_REMINDER_TIME_MIN ||
                                       item->snooze_until >= DESK_REMINDER_TIME_MAX)) ||
            item->text[0] == '\0' || memchr(item->text, '\0', sizeof(item->text)) == NULL)
        {
            return false;
        }
        for (size_t j = 0; j < i; ++j)
        {
            if (store->items[j].state != DESK_REMINDER_EMPTY && store->items[j].id == item->id)
            {
                return false;
            }
        }
    }
    return true;
}

static bool leap_year(int year)
{
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

bool desk_reminder_parse_local(const char *text, int64_t *timestamp)
{
    if (text == NULL || timestamp == NULL || strlen(text) != 19)
    {
        return false;
    }
    /* 严格校验，禁止 mktime 自动把 2 月 30 日归一成 3 月。 */
    for (int i = 0; i < 19; ++i)
    {
        char separator = i == 4 || i == 7 ? '-' : i == 10 ? ' ' : i == 13 || i == 16 ? ':' : '\0';
        if (separator != '\0' ? text[i] != separator : text[i] < '0' || text[i] > '9')
        {
            return false;
        }
    }
    int year, month, day, hour, minute, second;
    if (sscanf(text, "%4d-%2d-%2d %2d:%2d:%2d", &year, &month, &day, &hour, &minute, &second) != 6 ||
        year < 2025 || year > 2099 || month < 1 || month > 12 || hour > 23 || minute > 59 || second > 59)
    {
        return false;
    }
    static const int month_days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int limit = month_days[month - 1] + (month == 2 && leap_year(year));
    if (day < 1 || day > limit)
    {
        return false;
    }
    int64_t days = 0;
    for (int y = 1970; y < year; ++y)
    {
        days += leap_year(y) ? 366 : 365;
    }
    for (int m = 1; m < month; ++m)
    {
        days += month_days[m - 1] + (m == 2 && leap_year(year));
    }
    *timestamp = (days + day - 1) * DAY_SECONDS + hour * 3600 + minute * 60 + second - LOCAL_OFFSET;
    return *timestamp >= DESK_REMINDER_TIME_MIN && *timestamp < DESK_REMINDER_TIME_MAX;
}

bool desk_reminder_format_local(int64_t timestamp, char *text, size_t size)
{
    time_t local = (time_t)(timestamp + LOCAL_OFFSET);
    struct tm civil;
    return text != NULL && gmtime_r(&local, &civil) != NULL &&
           strftime(text, size, "%Y-%m-%d %H:%M:%S", &civil) != 0;
}

static bool weekday_matches(int64_t local_day, uint8_t weekdays)
{
    /* Unix 第 0 天是周四，对应周一编号 3。 */
    return (weekdays & (1u << ((local_day + 3) % 7))) != 0;
}

int64_t desk_reminder_next_repeat(int64_t after, uint32_t local_second, uint8_t weekdays)
{
    if (after < DESK_REMINDER_TIME_MIN || after >= DESK_REMINDER_TIME_MAX ||
        local_second >= DAY_SECONDS || weekdays == 0 || weekdays > 127)
    {
        return 0;
    }
    int64_t local_day = (after + LOCAL_OFFSET) / DAY_SECONDS;
    for (int i = 0; i <= 7; ++i)
    {
        int64_t candidate = (local_day + i) * DAY_SECONDS + local_second - LOCAL_OFFSET;
        if (candidate > after && candidate < DESK_REMINDER_TIME_MAX && weekday_matches(local_day + i, weekdays))
        {
            return candidate;
        }
    }
    return 0;
}

int desk_reminder_model_set(desk_reminder_store_t *store, desk_reminder_item_t *item, int64_t now)
{
    if (now < DESK_REMINDER_TIME_MIN || now >= DESK_REMINDER_TIME_MAX || item->repeat > DESK_REMINDER_WEEKLY ||
        item->alarm > 1 || item->text[0] == '\0' || memchr(item->text, '\0', sizeof(item->text)) == NULL ||
        item->next_fire < DESK_REMINDER_TIME_MIN || item->next_fire >= DESK_REMINDER_TIME_MAX ||
        (item->repeat == DESK_REMINDER_ONCE && item->next_fire <= now) ||
        (item->repeat == DESK_REMINDER_WEEKLY && (item->weekdays == 0 || item->weekdays > 127)))
    {
        return -1;
    }
    item->weekdays = item->repeat == DESK_REMINDER_DAILY ? 127 :
                     item->repeat == DESK_REMINDER_ONCE ? 0 : item->weekdays;
    item->local_second = (uint32_t)((item->next_fire + LOCAL_OFFSET) % DAY_SECONDS);
    if (item->repeat != DESK_REMINDER_ONCE)
    {
        /* 首次日期仍作为下界，周规则不得提前到用户指定日期之前。 */
        int64_t after = item->next_fire > now ? item->next_fire - 1 : now;
        item->next_fire = desk_reminder_next_repeat(after, item->local_second, item->weekdays);
        if (item->next_fire == 0)
        {
            return -1;
        }
    }
    int slot = -1;
    for (int i = 0; i < DESK_REMINDER_CAPACITY; ++i)
    {
        if (item->id != 0 && store->items[i].id == item->id && store->items[i].state != DESK_REMINDER_EMPTY)
        {
            slot = i;
            break;
        }
        if (item->id == 0 && (store->items[i].state == DESK_REMINDER_EMPTY ||
            store->items[i].state == DESK_REMINDER_COMPLETED || store->items[i].state == DESK_REMINDER_MISSED))
        {
            if (slot < 0)
            {
                slot = i;
            }
        }
    }
    if (slot < 0)
    {
        return item->id != 0 ? -2 : -3;
    }
    if (item->id == 0)
    {
        if (store->next_id >= INT32_MAX)
        {
            return -3;
        }
        item->id = store->next_id++;
    }
    item->state = DESK_REMINDER_ACTIVE;
    item->snooze_until = 0;
    store->items[slot] = *item;
    return slot;
}

bool desk_reminder_model_ack(desk_reminder_item_t *item, int64_t now)
{
    if (item->state != DESK_REMINDER_PENDING)
    {
        return false;
    }
    /* 校时回拨后仍以本次已触发的时间为下界，避免重复响同一个闹钟。 */
    int64_t fired = item->snooze_until != 0 ? item->snooze_until : item->next_fire;
    if (now < fired)
    {
        now = fired;
    }
    item->snooze_until = 0;
    if (item->repeat == DESK_REMINDER_ONCE)
    {
        item->state = DESK_REMINDER_COMPLETED;
    }
    else
    {
        item->next_fire = desk_reminder_next_repeat(now, item->local_second, item->weekdays);
        item->state = item->next_fire != 0 ? DESK_REMINDER_ACTIVE : DESK_REMINDER_COMPLETED;
        if (item->next_fire == 0)
        {
            item->next_fire = fired;
        }
    }
    return true;
}

bool desk_reminder_model_poll(desk_reminder_store_t *store, int64_t now)
{
    if (now < DESK_REMINDER_TIME_MIN || now >= DESK_REMINDER_TIME_MAX)
    {
        return false;
    }
    bool changed = false;
    for (size_t i = 0; i < DESK_REMINDER_CAPACITY; ++i)
    {
        desk_reminder_item_t *item = &store->items[i];
        if (item->state != DESK_REMINDER_ACTIVE)
        {
            continue;
        }
        int64_t due = item->snooze_until != 0 ? item->snooze_until : item->next_fire;
        if (due > now)
        {
            continue;
        }
        if (item->repeat != DESK_REMINDER_ONCE && item->snooze_until == 0)
        {
            /* 多天未开机只评估最近一次，不连续补响旧周期。 */
            int64_t local_day = (now + LOCAL_OFFSET) / DAY_SECONDS;
            for (int day = 0; day < 7; ++day)
            {
                int64_t candidate = (local_day - day) * DAY_SECONDS + item->local_second - LOCAL_OFFSET;
                if (candidate <= now && candidate >= due && weekday_matches(local_day - day, item->weekdays))
                {
                    item->next_fire = due = candidate;
                    break;
                }
            }
        }
        item->state = DESK_REMINDER_PENDING;
        if (now - due > DESK_REMINDER_CATCHUP_SECONDS)
        {
            desk_reminder_model_ack(item, now);
            if (item->repeat == DESK_REMINDER_ONCE)
            {
                item->state = DESK_REMINDER_MISSED;
            }
        }
        changed = true;
    }
    return changed;
}
