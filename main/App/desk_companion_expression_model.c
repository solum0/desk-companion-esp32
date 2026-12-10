#include "private/desk_companion_expression_model.h"
#include "noto_emoji.h"
#include <string.h>

static desk_expression_config_t s_config = DESK_EXPRESSION_CONFIG_DEFAULT;

bool desk_expression_config_valid(const desk_expression_config_t *config)
{
    return config != NULL && desk_expression_emotion_valid(config->default_emotion) &&
           desk_expression_emotion_valid(config->listening) && desk_expression_emotion_valid(config->thinking) &&
           (desk_expression_emotion_valid(config->speaking) ||
            strncmp(config->speaking, "backend", DESK_EXPRESSION_NAME_SIZE) == 0);
}

void desk_expression_config_set(const desk_expression_config_t *config)
{
    if (desk_expression_config_valid(config))
    {
        s_config = *config;
    }
}

bool desk_expression_emotion_valid(const char *emotion)
{
    return emotion != NULL && strnlen(emotion, DESK_EXPRESSION_NAME_SIZE) < DESK_EXPRESSION_NAME_SIZE &&
           noto_emoji_get_utf8(emotion) != NULL;
}

bool desk_expression_should_show(desk_expression_model_t *model, desk_device_state_t state,
                                  bool ready, bool page_available, uint32_t now_ms,
                                  uint32_t inactive_ms)
{
    if (model == NULL)
    {
        return false;
    }
    bool dialogue = state == DESK_DEVICE_IDLE || state == DESK_DEVICE_WAKING ||
                    state == DESK_DEVICE_LISTENING || state == DESK_DEVICE_THINKING ||
                    state == DESK_DEVICE_SPEAKING || state == DESK_DEVICE_RESUMING;
    if (!s_config.enabled || !ready || !dialogue || !page_available)
    {
        desk_expression_model_dismiss(model);
        return false;
    }
    /* 已显示时继续反馈对话心情；只有退出或高优先级页面才结束显示。 */
    if (model->visible)
    {
        return true;
    }
    if (state != DESK_DEVICE_IDLE)
    {
        model->idle_waiting = false;
        return false;
    }
    if (!model->idle_waiting)
    {
        model->idle_waiting = true;
        model->idle_started_ms = now_ms;
    }
    /* 同时满足连续空闲和无触摸；从相机或对话返回后重新等待完整时长。
     * 无符号差值允许 LVGL 毫秒时钟回绕，长按也由输入设备持续刷新活动时间。 */
    if ((uint32_t)(now_ms - model->idle_started_ms) >= DESK_EXPRESSION_IDLE_TIMEOUT_MS &&
        inactive_ms >= DESK_EXPRESSION_IDLE_TIMEOUT_MS)
    {
        model->visible = true;
    }
    return model->visible;
}

void desk_expression_model_dismiss(desk_expression_model_t *model)
{
    if (model != NULL)
    {
        *model = (desk_expression_model_t){0};
    }
}

const char *desk_expression_for_state(desk_device_state_t state, const char *emotion)
{
    if (state == DESK_DEVICE_WAKING || state == DESK_DEVICE_LISTENING || state == DESK_DEVICE_RESUMING)
    {
        return s_config.listening;
    }
    if (state == DESK_DEVICE_THINKING)
    {
        return s_config.thinking;
    }
    if (state == DESK_DEVICE_SPEAKING)
    {
        if (strcmp(s_config.speaking, "backend") != 0)
        {
            return s_config.speaking;
        }
        return desk_expression_emotion_valid(emotion) ? emotion : s_config.default_emotion;
    }
    return s_config.default_emotion;
}

const char *desk_expression_phase(desk_device_state_t state)
{
    switch (state)
    {
        case DESK_DEVICE_WAKING:
        case DESK_DEVICE_LISTENING:
        case DESK_DEVICE_RESUMING:
            return "Listening";
        case DESK_DEVICE_THINKING:
            return "Thinking";
        case DESK_DEVICE_SPEAKING:
            return "Speaking";
        default:
            return "Ready";
    }
}

const void *desk_expression_find_asset(const void *data, size_t size, const char *name)
{
    typedef struct
    {
        char magic[4];
        uint16_t version, width, height, count;
        uint32_t total;
    } header_t;
    typedef struct
    {
        char name[DESK_EXPRESSION_NAME_SIZE];
        uint32_t offset, length;
    } entry_t;
    if (data == NULL || name == NULL || size < sizeof(header_t))
    {
        return NULL;
    }
    header_t header;
    memcpy(&header, data, sizeof(header));
    if (memcmp(header.magic, "DXE1", 4) != 0 || header.version != 1 ||
        header.width != DESK_EXPRESSION_SIZE || header.height != DESK_EXPRESSION_SIZE ||
        header.count == 0 || header.count > 64 || header.total > size ||
        header.total < sizeof(header) + header.count * sizeof(entry_t))
    {
        return NULL;
    }
    uint32_t minimum = sizeof(header) + header.count * sizeof(entry_t);
    for (uint16_t index = 0; index < header.count; ++index)
    {
        entry_t entry;
        memcpy(&entry, (const uint8_t *)data + sizeof(header) + index * sizeof(entry), sizeof(entry));
        if (memchr(entry.name, '\0', sizeof(entry.name)) == NULL || entry.offset < minimum ||
            entry.offset % 4 != 0 || entry.offset > header.total ||
            entry.length != DESK_EXPRESSION_SIZE * DESK_EXPRESSION_SIZE * 3 ||
            entry.length > header.total - entry.offset)
        {
            return NULL;
        }
        if (strcmp(entry.name, name) == 0)
        {
            return (const uint8_t *)data + entry.offset;
        }
    }
    return NULL;
}
