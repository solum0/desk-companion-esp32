#pragma once
/* App 内部协议适配，不把 MCP 原厂类型暴露到提醒业务接口。 */
#include "esp_mcp_engine.h"
esp_err_t desk_reminder_mcp_register(esp_mcp_t *engine);
