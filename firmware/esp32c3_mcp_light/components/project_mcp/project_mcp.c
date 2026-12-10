#include "project_mcp.h"
#include "project_json.h"
#include <stdbool.h>
#include <string.h>

static project_mcp_config_t s_config;
static cJSON *s_tools;

static cJSON *mcp_error(int code, const char *message)
{
    cJSON *error = cJSON_CreateObject();
    if (error != NULL)
    {
        cJSON_AddNumberToObject(error, "code", code);
        cJSON_AddStringToObject(error, "message", message);
    }
    return error;
}

project_status_t project_mcp_init(const project_mcp_config_t *config)
{
    if (config == NULL || config->call_tool == NULL || config->server_name == NULL ||
        config->tools_json == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }
    if (s_tools != NULL)
    {
        return PROJECT_ERR_INVALID_STATE;
    }
    cJSON *tools = project_json_parse(config->tools_json, strlen(config->tools_json));
    if (!cJSON_IsArray(tools))
    {
        cJSON_Delete(tools);
        return PROJECT_ERR_INVALID_ARG;
    }
    const cJSON *tool;
    cJSON_ArrayForEach(tool, tools)
    {
        if (!cJSON_IsString(cJSON_GetObjectItemCaseSensitive(tool, "name")) ||
            !cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(tool, "inputSchema")))
        {
            cJSON_Delete(tools);
            return PROJECT_ERR_INVALID_ARG;
        }
    }
    s_tools = tools;
    s_config = *config;
    return PROJECT_OK;
}

static bool mcp_has_tool(const char *name)
{
    const cJSON *tool;
    cJSON_ArrayForEach(tool, s_tools)
    {
        if (strcmp(cJSON_GetObjectItemCaseSensitive(tool, "name")->valuestring, name) == 0)
        {
            return true;
        }
    }
    return false;
}

static cJSON *mcp_call_tool(const cJSON *params, cJSON **error)
{
    cJSON *name = cJSON_GetObjectItemCaseSensitive(params, "name");
    cJSON *arguments = cJSON_GetObjectItemCaseSensitive(params, "arguments");
    if (!cJSON_IsObject(params) || !cJSON_IsString(name) || !mcp_has_tool(name->valuestring) ||
        (arguments != NULL && !cJSON_IsObject(arguments)))
    {
        *error = mcp_error(-32602, "Unknown tool or invalid arguments");
        return NULL;
    }
    char *args = arguments != NULL ? cJSON_PrintUnformatted(arguments) : NULL;
    if (arguments != NULL && args == NULL)
    {
        return NULL;
    }
    char output[512] = {0};
    project_status_t status = s_config.call_tool(name->valuestring, args != NULL ? args : "{}",
                                                output, sizeof(output), s_config.context);
    output[sizeof(output) - 1] = '\0';
    cJSON_free(args);
    if (status == PROJECT_ERR_INVALID_ARG)
    {
        *error = mcp_error(-32602, output[0] != '\0' ? output : "Invalid tool arguments");
        return NULL;
    }
    cJSON *result = cJSON_CreateObject();
    cJSON *content = cJSON_CreateArray();
    cJSON *item = cJSON_CreateObject();
    if (result == NULL || content == NULL || item == NULL)
    {
        cJSON_Delete(result);
        cJSON_Delete(content);
        cJSON_Delete(item);
        return NULL;
    }
    cJSON_AddStringToObject(item, "type", "text");
    cJSON_AddStringToObject(item, "text", output);
    cJSON_AddItemToArray(content, item);
    cJSON_AddItemToObject(result, "content", content);
    cJSON_AddBoolToObject(result, "isError", status != PROJECT_OK);
    return result;
}

project_status_t project_mcp_process(const char *message, size_t length, char **response)
{
    if (response == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }
    *response = NULL;
    if (s_tools == NULL)
    {
        return PROJECT_ERR_INVALID_STATE;
    }
    cJSON *request = project_json_parse(message, length);
    cJSON *id = cJSON_GetObjectItemCaseSensitive(request, "id");
    cJSON *version = cJSON_GetObjectItemCaseSensitive(request, "jsonrpc");
    cJSON *method = cJSON_GetObjectItemCaseSensitive(request, "method");
    cJSON *params = cJSON_GetObjectItemCaseSensitive(request, "params");
    cJSON *result = NULL;
    cJSON *error = NULL;
    bool valid_id = cJSON_IsString(id) || cJSON_IsNumber(id);
    bool valid_envelope = cJSON_IsObject(request) && cJSON_IsString(version) &&
                          strcmp(version->valuestring, "2.0") == 0 &&
                          (id == NULL || valid_id);
    bool duplicate_key = false;
    const cJSON *field;
    cJSON_ArrayForEach(field, request)
    {
        if (field->string != NULL && cJSON_GetObjectItemCaseSensitive(request, field->string) != field)
        {
            duplicate_key = true;
            break;
        }
    }
    if (request == NULL)
    {
        error = mcp_error(-32700, "Parse error");
    }
    else if (!valid_envelope || duplicate_key)
    {
        error = mcp_error(-32600, "Invalid JSON-RPC request");
        valid_id = false;
    }
    else if (method == NULL && valid_id &&
             ((cJSON_GetObjectItemCaseSensitive(request, "result") != NULL) !=
              (cJSON_GetObjectItemCaseSensitive(request, "error") != NULL)))
    {
        /* Streamable HTTP 接受客户端 response；本服务没有发起中的请求。 */
        cJSON_Delete(request);
        return PROJECT_OK;
    }
    else if (!cJSON_IsString(method) || (params != NULL && !cJSON_IsObject(params)))
    {
        error = mcp_error(-32600, "Invalid method or params");
    }
    else if (id == NULL)
    {
        /* 通知不执行工具、不生成响应，避免无 id 消息产生硬件副作用。 */
        cJSON_Delete(request);
        return PROJECT_OK;
    }
    else if (strcmp(method->valuestring, "initialize") == 0)
    {
        cJSON *protocol = cJSON_GetObjectItemCaseSensitive(params, "protocolVersion");
        if (!cJSON_IsString(protocol) ||
            !cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(params, "clientInfo")) ||
            !cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(params, "capabilities")))
        {
            error = mcp_error(-32602, "Invalid initialize parameters");
        }
        else
        {
            result = cJSON_CreateObject();
            if (result != NULL)
            {
                const char *negotiated = strcmp(protocol->valuestring, "2025-03-26") == 0 ?
                                         "2025-03-26" : "2025-06-18";
                cJSON_AddStringToObject(result, "protocolVersion", negotiated);
                cJSON *capabilities = cJSON_AddObjectToObject(result, "capabilities");
                cJSON_AddObjectToObject(capabilities, "tools");
                cJSON *info = cJSON_AddObjectToObject(result, "serverInfo");
                cJSON_AddStringToObject(info, "name", s_config.server_name);
                cJSON_AddStringToObject(info, "version", "1.0.0");
            }
        }
    }
    else if (strcmp(method->valuestring, "ping") == 0)
    {
        result = cJSON_CreateObject();
    }
    else if (strcmp(method->valuestring, "tools/list") == 0)
    {
        if (cJSON_GetObjectItemCaseSensitive(params, "cursor") != NULL)
        {
            error = mcp_error(-32602, "This tool list has no pagination cursor");
        }
        else
        {
            result = cJSON_CreateObject();
            cJSON *tools = cJSON_Duplicate(s_tools, true);
            if (result != NULL && tools != NULL)
            {
                cJSON_AddItemToObject(result, "tools", tools);
            }
            else
            {
                cJSON_Delete(tools);
                cJSON_Delete(result);
                result = NULL;
            }
        }
    }
    else if (strcmp(method->valuestring, "tools/call") == 0)
    {
        result = mcp_call_tool(params, &error);
    }
    else
    {
        error = mcp_error(-32601, "Method not found");
    }
    cJSON *envelope = cJSON_CreateObject();
    if (envelope != NULL)
    {
        cJSON_AddStringToObject(envelope, "jsonrpc", "2.0");
        cJSON_AddItemToObject(envelope, "id", valid_id ? cJSON_Duplicate(id, true) : cJSON_CreateNull());
        if (error != NULL)
        {
            cJSON_AddItemToObject(envelope, "error", error);
            error = NULL;
        }
        else if (result != NULL)
        {
            cJSON_AddItemToObject(envelope, "result", result);
            result = NULL;
        }
        else
        {
            cJSON_AddItemToObject(envelope, "error", mcp_error(-32603, "Internal error"));
        }
        *response = cJSON_PrintUnformatted(envelope);
    }
    cJSON_Delete(envelope);
    cJSON_Delete(result);
    cJSON_Delete(error);
    cJSON_Delete(request);
    return *response != NULL ? PROJECT_OK : PROJECT_ERR_NO_MEM;
}
