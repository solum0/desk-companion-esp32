#pragma once

#include "project_tool.h"

typedef struct
{
    const char *server_name;
    const char *tools_json; /* JSON 工具数组，含 name/description/inputSchema。 */
    project_tool_callback_t call_tool;
    void *context;
} project_mcp_config_t;

/* 配置字符串必须在组件运行期间保持有效。 */
project_status_t project_mcp_init(const project_mcp_config_t *config);
/* 纯协议处理，无网络依赖；notification 的 response 为 NULL；结果用 free 释放。 */
project_status_t project_mcp_process(const char *message, size_t length, char **response);
/* HTTP port 负责鉴权、Origin、协议版本和消息长度。 */
project_status_t project_mcp_http_start(void);
