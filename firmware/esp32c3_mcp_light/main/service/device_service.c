#include "service/device_service.h"
#include "project_json.h"
#include "project_ws2812.h"
#include "project_wifi.h"
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

typedef struct
{
    bool on;
    bool blink;
    uint8_t red;
    uint8_t green;
    uint8_t blue;
    uint8_t brightness;
    uint32_t period_ms;
    TickType_t last_tick;
    project_status_t hardware_status;
} device_state_t;

static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;
static device_state_t s_state;
static const char s_tools[] =
    "[{\"name\":\"get_status\",\"description\":\"Read Wi-Fi and LED state\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}},"
    "{\"name\":\"set_led\",\"description\":\"Set all WS2812 LEDs; stops blinking\","
    "\"inputSchema\":{\"type\":\"object\",\"minProperties\":1,\"additionalProperties\":false,"
    "\"properties\":{\"on\":{\"type\":\"boolean\"},"
    "\"red\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":255},"
    "\"green\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":255},"
    "\"blue\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":255},"
    "\"brightness\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":255}}}},"
    "{\"name\":\"set_blink\",\"description\":\"Enable or disable blinking\","
    "\"inputSchema\":{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"enabled\"],"
    "\"properties\":{\"enabled\":{\"type\":\"boolean\"},"
    "\"period_ms\":{\"type\":\"integer\",\"minimum\":50,\"maximum\":3600000}}}}]";

static project_status_t device_apply(void)
{
    s_state.hardware_status = project_ws2812_set_rgb(s_state.red, s_state.green, s_state.blue,
                                                    s_state.on ? s_state.brightness : 0);
    return s_state.hardware_status;
}

static void device_task(void *context)
{
    (void)context;
    while (true)
    {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        TickType_t now = xTaskGetTickCount();
        if (s_state.blink && now - s_state.last_tick >= pdMS_TO_TICKS(s_state.period_ms))
        {
            s_state.on = !s_state.on;
            s_state.last_tick = now;
            device_apply();
        }
        xSemaphoreGive(s_lock);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

project_status_t device_service_start(bool blink_enabled, uint32_t period_ms)
{
    if (s_task != NULL)
    {
        return PROJECT_ERR_INVALID_STATE;
    }
    if (period_ms < 50 || period_ms > 3600000)
    {
        return PROJECT_ERR_INVALID_ARG;
    }
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL)
    {
        return PROJECT_ERR_NO_MEM;
    }
    s_state = (device_state_t){
        .blink = blink_enabled,
        .red = 16,
        .green = 16,
        .blue = 16,
        .brightness = 255,
        .period_ms = period_ms,
        .last_tick = xTaskGetTickCount(),
    };
    if (xTaskCreate(device_task, "device_service", 3072, NULL, 5, &s_task) != pdPASS)
    {
        vSemaphoreDelete(s_lock);
        s_lock = NULL;
        return PROJECT_ERR_NO_MEM;
    }
    return PROJECT_OK;
}

const char *device_service_tools_json(void)
{
    return s_tools;
}

static bool device_valid_number(const cJSON *item, int minimum, int maximum)
{
    return cJSON_IsNumber(item) && item->valuedouble >= minimum &&
           item->valuedouble <= maximum && item->valuedouble == item->valueint;
}

static bool device_validate_args(const char *name, const cJSON *args)
{
    bool is_led = strcmp(name, "set_led") == 0;
    bool is_blink = strcmp(name, "set_blink") == 0;
    bool is_status = strcmp(name, "get_status") == 0;
    if (!cJSON_IsObject(args) || (!is_led && !is_blink && !is_status))
    {
        return false;
    }
    const cJSON *item;
    cJSON_ArrayForEach(item, args)
    {
        /* 严格验证字段并拒绝重复键，避免不同解析器给出不同控制值。 */
        if (item->string == NULL || cJSON_GetObjectItemCaseSensitive(args, item->string) != item)
        {
            return false;
        }
        if (is_led && strcmp(item->string, "on") == 0)
        {
            if (!cJSON_IsBool(item))
            {
                return false;
            }
        }
        else if (is_led && (strcmp(item->string, "red") == 0 || strcmp(item->string, "green") == 0 ||
                            strcmp(item->string, "blue") == 0 || strcmp(item->string, "brightness") == 0))
        {
            if (!device_valid_number(item, 0, 255))
            {
                return false;
            }
        }
        else if (is_blink && strcmp(item->string, "enabled") == 0)
        {
            if (!cJSON_IsBool(item))
            {
                return false;
            }
        }
        else if (is_blink && strcmp(item->string, "period_ms") == 0)
        {
            if (!device_valid_number(item, 50, 3600000))
            {
                return false;
            }
        }
        else
        {
            return false;
        }
    }
    return (!is_led || cJSON_GetArraySize(args) > 0) &&
           (!is_blink || cJSON_IsBool(cJSON_GetObjectItemCaseSensitive(args, "enabled")));
}

project_status_t device_service_call_tool(const char *name, const char *arguments,
                                         char *output, size_t capacity, void *context)
{
    (void)context;
    if (name == NULL || arguments == NULL || output == NULL || capacity == 0)
    {
        return PROJECT_ERR_INVALID_ARG;
    }
    if (s_task == NULL)
    {
        snprintf(output, capacity, "Device service unavailable");
        return PROJECT_ERR_INVALID_STATE;
    }
    cJSON *args = project_json_parse(arguments, strlen(arguments));
    if (!device_validate_args(name, args))
    {
        cJSON_Delete(args);
        snprintf(output, capacity, "Unknown tool, duplicate field, or invalid argument");
        return PROJECT_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    project_status_t status = PROJECT_OK;
    if (strcmp(name, "set_led") == 0)
    {
        cJSON *item = cJSON_GetObjectItemCaseSensitive(args, "on");
        s_state.on = item != NULL ? cJSON_IsTrue(item) : true;
        item = cJSON_GetObjectItemCaseSensitive(args, "red");
        if (item != NULL)
        {
            s_state.red = item->valueint;
        }
        item = cJSON_GetObjectItemCaseSensitive(args, "green");
        if (item != NULL)
        {
            s_state.green = item->valueint;
        }
        item = cJSON_GetObjectItemCaseSensitive(args, "blue");
        if (item != NULL)
        {
            s_state.blue = item->valueint;
        }
        item = cJSON_GetObjectItemCaseSensitive(args, "brightness");
        if (item != NULL)
        {
            s_state.brightness = item->valueint;
        }
        s_state.blink = false;
        status = device_apply();
    }
    else if (strcmp(name, "set_blink") == 0)
    {
        s_state.blink = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(args, "enabled"));
        cJSON *period = cJSON_GetObjectItemCaseSensitive(args, "period_ms");
        if (period != NULL)
        {
            s_state.period_ms = period->valueint;
        }
        s_state.last_tick = xTaskGetTickCount();
    }
    int length = snprintf(output, capacity,
        "{\"wifi_connected\":%s,\"on\":%s,\"red\":%u,\"green\":%u,\"blue\":%u,"
        "\"brightness\":%u,\"blink\":%s,\"period_ms\":%lu,\"hardware_status\":%d}",
        project_wifi_is_connected() ? "true" : "false", s_state.on ? "true" : "false",
        s_state.red, s_state.green, s_state.blue, s_state.brightness,
        s_state.blink ? "true" : "false", (unsigned long)s_state.period_ms, s_state.hardware_status);
    xSemaphoreGive(s_lock);
    cJSON_Delete(args);
    if (length < 0 || (size_t)length >= capacity)
    {
        return PROJECT_ERR_NO_MEM;
    }
    return status;
}
