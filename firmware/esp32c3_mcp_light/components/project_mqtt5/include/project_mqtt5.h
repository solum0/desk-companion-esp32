#pragma once

#include "project_tool.h"

/* URI 为空时不创建客户端并成功返回；设备 MAC 自动作为 client ID/topic 后缀。 */
project_status_t project_mqtt5_start(project_tool_callback_t callback, void *context);
