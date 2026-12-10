#include "private/desk_companion_reminder_mcp.h"
#include "desk_companion_reminder.h"
#include "esp_mcp_tool.h"
#include "cJSON.h"
#include <stdlib.h>
#include <string.h>

static esp_err_t reminder_error(esp_mcp_tool_result_t *result, const char *message)
{
    esp_mcp_tool_result_set_is_error(result, true);
    return esp_mcp_tool_result_add_text(result, message);
}

static esp_err_t reminder_result(esp_mcp_tool_result_t *result, cJSON *json)
{
    if (json == NULL)
    {
        return reminder_error(result, "设备内存不足，操作结果请重新查询。");
    }
    char *text = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    if (text == NULL)
    {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t error = esp_mcp_tool_result_add_text(result, text);
    cJSON_free(text);
    return error;
}

static cJSON *reminder_item_json(const desk_reminder_item_t *item)
{
    static const char *states[] = {"empty", "active", "ringing", "completed", "missed"};
    static const char *repeats[] = {"once", "daily", "weekly"};
    char time[32] = {0};
    desk_reminder_format_local(item->snooze_until != 0 ? item->snooze_until : item->next_fire, time, sizeof(time));
    cJSON *json = cJSON_CreateObject();
    if (json != NULL)
    {
        cJSON_AddNumberToObject(json, "id", item->id);
        cJSON_AddStringToObject(json, "text", item->text);
        cJSON_AddStringToObject(json, "time", time);
        cJSON_AddStringToObject(json, "timezone", "Asia/Shanghai");
        cJSON_AddStringToObject(json, "repeat", repeats[item->repeat]);
        cJSON_AddNumberToObject(json, "weekdays", item->weekdays);
        cJSON_AddStringToObject(json, "state", states[item->state]);
        cJSON_AddBoolToObject(json, "alarm", item->alarm != 0);
        cJSON_AddBoolToObject(json, "saved", true);
    }
    return json;
}

static esp_err_t reminder_status(esp_mcp_tool_result_t *result, desk_companion_status_t status)
{
    return reminder_error(result, status == DESK_COMPANION_STATUS_NOT_FOUND ? "未找到该提醒 ID。请先查询列表。" :
        status == DESK_COMPANION_STATUS_NO_MEMORY ? "提醒已满或内存不足，最多同时保存 16 条。" :
        status == DESK_COMPANION_STATUS_IO ? "提醒存储不可用，未保存本次操作，请检查设备日志。" :
        "参数或状态不正确。请检查 ID、日期、重复规则和设备校时状态。");
}

static esp_err_t reminder_time(const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result)
{
    (void)properties;
    int64_t now = desk_reminder_now();
    if (now < DESK_REMINDER_TIME_MIN || now >= DESK_REMINDER_TIME_MAX)
    {
        return reminder_error(result, "设备尚未校时，请联网后重试，暂不能设置闹钟。");
    }
    char time[32];
    desk_reminder_format_local(now, time, sizeof(time));
    cJSON *json = cJSON_CreateObject();
    if (json != NULL)
    {
        cJSON_AddStringToObject(json, "time", time);
        cJSON_AddNumberToObject(json, "unix_seconds", (double)now);
        cJSON_AddStringToObject(json, "timezone", "Asia/Shanghai");
    }
    return reminder_result(result, json);
}

static esp_err_t reminder_set(const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result)
{
    const char *text = esp_mcp_property_list_get_property_string(properties, "text");
    const char *time = esp_mcp_property_list_get_property_string(properties, "time");
    const char *repeat = esp_mcp_property_list_get_property_string(properties, "repeat");
    int id = esp_mcp_property_list_get_property_int(properties, "id");
    int seconds = esp_mcp_property_list_get_property_int(properties, "delay_seconds");
    int weekdays = esp_mcp_property_list_get_property_int(properties, "weekdays");
    desk_reminder_item_t item = {0};
    if (text == NULL || text[0] == '\0' || strlen(text) >= sizeof(item.text) || repeat == NULL ||
        id < 0 || seconds < 0 || seconds > 2592000 || weekdays < 0 || weekdays > 127)
    {
        return reminder_error(result, "内容不能为空且最多 159 字节 UTF-8；延时范围为 1 秒到 30 天。");
    }
    if (strcmp(repeat, "once") == 0)
    {
        item.repeat = DESK_REMINDER_ONCE;
    }
    else if (strcmp(repeat, "daily") == 0)
    {
        item.repeat = DESK_REMINDER_DAILY;
    }
    else if (strcmp(repeat, "weekly") == 0)
    {
        item.repeat = DESK_REMINDER_WEEKLY;
    }
    else
    {
        return reminder_error(result, "repeat 只能是 once、daily 或 weekly。");
    }
    if ((seconds != 0 && (item.repeat != DESK_REMINDER_ONCE || (time != NULL && time[0] != '\0'))) ||
        (seconds == 0 && !desk_reminder_parse_local(time, &item.next_fire)))
    {
        return reminder_error(result, "请选择未来的北京时间 YYYY-MM-DD HH:MM:SS，或一次性 delay_seconds。两者不能同时填写。");
    }
    if (desk_reminder_now() < DESK_REMINDER_TIME_MIN)
    {
        return reminder_error(result, "设备尚未完成联网校时，未保存提醒，请稍后重试。");
    }
    item.id = (uint32_t)id;
    item.weekdays = (uint8_t)weekdays;
    item.alarm = esp_mcp_property_list_get_property_bool(properties, "alarm");
    memcpy(item.text, text, strlen(text) + 1);
    desk_companion_status_t status = desk_reminder_execute(DESK_REMINDER_SET, &item, (uint32_t)seconds);
    return status == DESK_COMPANION_STATUS_OK ? reminder_result(result, reminder_item_json(&item)) : reminder_status(result, status);
}

static esp_err_t reminder_list(const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result)
{
    (void)properties;
    desk_reminder_store_t *store = malloc(sizeof(*store));
    if (store == NULL)
    {
        return ESP_ERR_NO_MEM;
    }
    desk_companion_status_t status = desk_reminder_snapshot(store);
    cJSON *array = status == DESK_COMPANION_STATUS_OK ? cJSON_CreateArray() : NULL;
    if (array != NULL)
    {
        for (size_t i = 0; i < DESK_REMINDER_CAPACITY; ++i)
        {
            if (store->items[i].state != DESK_REMINDER_EMPTY)
            {
                cJSON *item = reminder_item_json(&store->items[i]);
                if (item == NULL)
                {
                    cJSON_Delete(array);
                    array = NULL;
                    break;
                }
                cJSON_AddItemToArray(array, item);
            }
        }
    }
    free(store);
    return status == DESK_COMPANION_STATUS_OK ? reminder_result(result, array) : reminder_status(result, status);
}

static esp_err_t reminder_change(const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result,
                                 desk_reminder_action_t action)
{
    int id = esp_mcp_property_list_get_property_int(properties, "id");
    int seconds = action == DESK_REMINDER_SNOOZE ? esp_mcp_property_list_get_property_int(properties, "seconds") : 0;
    if (id <= 0 || seconds < 0 || seconds > 86400)
    {
        return reminder_error(result, "请提供有效的提醒 ID 和延时秒数。");
    }
    desk_reminder_item_t item = {.id = (uint32_t)id};
    desk_companion_status_t status = desk_reminder_execute(action, &item, (uint32_t)seconds);
    return status == DESK_COMPANION_STATUS_OK ? esp_mcp_tool_result_add_text(result, "操作已保存。") : reminder_status(result, status);
}

static esp_err_t reminder_delete(const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result)
{
    return reminder_change(properties, result, DESK_REMINDER_DELETE);
}

static esp_err_t reminder_snooze(const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result)
{
    return reminder_change(properties, result, DESK_REMINDER_SNOOZE);
}

static esp_err_t reminder_stop(const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result)
{
    return reminder_change(properties, result, DESK_REMINDER_ACK);
}

static esp_err_t reminder_property(esp_mcp_tool_t *tool, esp_mcp_property_t *property)
{
    if (property == NULL)
    {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t error = esp_mcp_tool_add_property(tool, property);
    if (error != ESP_OK)
    {
        esp_mcp_property_destroy(property);
    }
    return error;
}

esp_err_t desk_reminder_mcp_register(esp_mcp_t *engine)
{
    static const struct
    {
        const char *name;
        const char *description;
        esp_mcp_tool_callback_ex_t callback;
    } definitions[] = {
        {"self.reminder.get_time", "获取设备当前北京时间。设置绝对日期前先调用，避免猜测今天日期。未校时会报错。", reminder_time},
        {"self.reminder.set", "设置或修改本地闹钟/事件提醒。id=0 新增，非零修改。text 是屏幕显示内容，最多159 UTF-8字节。alarm区分闹钟与事件，均响铃。time为北京时间YYYY-MM-DD HH:MM:SS；delay_seconds非零表示一次性倒计时，此时时间为空。repeat为once/daily/weekly；weekly的weekdays位掩码：周一1、周二2、周三4、周四8、周五16、周六32、周日64，工作日31。每天/每周可提供今天已过去的钟点，自动排到下一次。成功返回ID和已保存时间，失败不能宣称设置成功。", reminder_set},
        {"self.reminder.list", "列出设备本地提醒、ID、时间、重复规则和状态。修改/删除前先查询。", reminder_list},
        {"self.reminder.delete", "按ID删除提醒，包括以后的重复周期。", reminder_delete},
        {"self.reminder.snooze", "按ID延后提醒，seconds默认600秒，最多86400秒，不改变每日/每周原始钟点。", reminder_snooze},
        {"self.reminder.stop", "按ID停止当前到期提醒，本次结束，保留以后重复周期。", reminder_stop},
    };
    for (size_t i = 0; i < sizeof(definitions) / sizeof(definitions[0]); ++i)
    {
        esp_mcp_tool_t *tool = esp_mcp_tool_create_ex(definitions[i].name, NULL, definitions[i].description, definitions[i].callback);
        if (tool == NULL)
        {
            return ESP_ERR_NO_MEM;
        }
        esp_err_t error = ESP_OK;
        if (i == 1)
        {
            error = reminder_property(tool, esp_mcp_property_create("text", ESP_MCP_PROPERTY_TYPE_STRING));
            if (error == ESP_OK)
            {
                error = reminder_property(tool, esp_mcp_property_create_with_string("time", ""));
            }
            if (error == ESP_OK)
            {
                error = reminder_property(tool, esp_mcp_property_create_with_string("repeat", "once"));
            }
            if (error == ESP_OK)
            {
                error = reminder_property(tool, esp_mcp_property_create_with_int_and_range("id", 0, 0, INT32_MAX - 1));
            }
            if (error == ESP_OK)
            {
                error = reminder_property(tool, esp_mcp_property_create_with_int_and_range("delay_seconds", 0, 0, 2592000));
            }
            if (error == ESP_OK)
            {
                error = reminder_property(tool, esp_mcp_property_create_with_int_and_range("weekdays", 0, 0, 127));
            }
            if (error == ESP_OK)
            {
                error = reminder_property(tool, esp_mcp_property_create_with_bool("alarm", false));
            }
        }
        else if (i >= 3)
        {
            error = reminder_property(tool, esp_mcp_property_create_with_range("id", 1, INT32_MAX - 1));
            if (i == 4 && error == ESP_OK)
            {
                error = reminder_property(tool, esp_mcp_property_create_with_int_and_range("seconds", 600, 1, 86400));
            }
        }
        if (error == ESP_OK)
        {
            error = esp_mcp_add_tool(engine, tool);
        }
        if (error != ESP_OK)
        {
            esp_mcp_tool_destroy(tool);
            return error;
        }
    }
    return ESP_OK;
}
