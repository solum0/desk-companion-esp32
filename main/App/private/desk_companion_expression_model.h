#ifndef DESK_COMPANION_EXPRESSION_MODEL_H
#define DESK_COMPANION_EXPRESSION_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "desk_companion_device_state.h"

#define DESK_EXPRESSION_NAME_SIZE 24
#define DESK_EXPRESSION_SIZE 128
#define DESK_EXPRESSION_IDLE_TIMEOUT_MS 15000U

typedef struct
{
    uint32_t revision;
    bool enabled;
    bool auto_ready; /* 保留旧版配置协议字段；显示入口统一由空闲超时控制。 */
    bool rearm_on_wake; /* 唤醒不再绕过空闲计时，也不撤销触摸退出。 */
    char default_emotion[DESK_EXPRESSION_NAME_SIZE];
    char listening[DESK_EXPRESSION_NAME_SIZE];
    char thinking[DESK_EXPRESSION_NAME_SIZE];
    char speaking[DESK_EXPRESSION_NAME_SIZE]; /* backend 表示使用后端心情。 */
} desk_expression_config_t;

#define DESK_EXPRESSION_CONFIG_DEFAULT { .enabled = true, .auto_ready = true, \
    .rearm_on_wake = true, .default_emotion = "neutral", .listening = "confident", \
    .thinking = "thinking", .speaking = "backend" }

/* 只允许设备已有资源；所有调用须在图形锁内串行化。 */
bool desk_expression_config_valid(const desk_expression_config_t *config);
void desk_expression_config_set(const desk_expression_config_t *config);

typedef struct
{
    bool visible;
    bool idle_waiting;
    uint32_t idle_started_ms;
} desk_expression_model_t;

/* 显示决策不操作 LVGL、Flash 或音频；调用方负责串行化。 */
bool desk_expression_should_show(desk_expression_model_t *model, desk_device_state_t state,
                                  bool ready, bool page_available, uint32_t now_ms,
                                  uint32_t inactive_ms);
void desk_expression_model_dismiss(desk_expression_model_t *model);
const char *desk_expression_for_state(desk_device_state_t state, const char *emotion);
const char *desk_expression_phase(desk_device_state_t state);
bool desk_expression_emotion_valid(const char *emotion);
const void *desk_expression_find_asset(const void *data, size_t size, const char *name);

#endif
