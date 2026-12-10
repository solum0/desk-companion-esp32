#include "project_mcp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sdkconfig.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "nvs.h"

#if CONFIG_PROJECT_MCP_ENABLED
static const char *TAG = "mcp_http";
static httpd_handle_t s_server;
static char s_token[33];
static int64_t s_window_start;
static unsigned s_window_count;

static esp_err_t mcp_load_token(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("mcp_identity", NVS_READWRITE, &handle);
    if (err != ESP_OK)
    {
        return err;
    }
    size_t length = sizeof(s_token);
    err = nvs_get_str(handle, "token", s_token, &length);
    if (err == ESP_ERR_NVS_NOT_FOUND)
    {
        uint8_t random[16];
        esp_fill_random(random, sizeof(random));
        for (size_t i = 0; i < sizeof(random); ++i)
        {
            snprintf(s_token + i * 2, 3, "%02x", random[i]);
        }
        err = nvs_set_str(handle, "token", s_token);
        if (err == ESP_OK)
        {
            err = nvs_commit(handle);
        }
    }
    nvs_close(handle);
    if (err == ESP_OK && (strlen(s_token) != 32 || strspn(s_token, "0123456789abcdef") != 32))
    {
        return ESP_ERR_INVALID_STATE;
    }
    return err;
}

static esp_err_t mcp_http_reply(httpd_req_t *request, const char *status, const char *text)
{
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "text/plain");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_send(request, text, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t mcp_http_handler(httpd_req_t *request)
{
    char header[256];
    size_t origin_len = httpd_req_get_hdr_value_len(request, "Origin");
    if (origin_len > 0 && (origin_len >= sizeof(header) ||
        httpd_req_get_hdr_value_str(request, "Origin", header, sizeof(header)) != ESP_OK ||
        CONFIG_PROJECT_MCP_ALLOWED_ORIGIN[0] == '\0' ||
        strcmp(header, CONFIG_PROJECT_MCP_ALLOWED_ORIGIN) != 0))
    {
        return mcp_http_reply(request, "403 Forbidden", "Origin rejected");
    }
    char expected[40];
    snprintf(expected, sizeof(expected), "Bearer %s", s_token);
    if (httpd_req_get_hdr_value_str(request, "Authorization", header, sizeof(header)) != ESP_OK ||
        strlen(header) != strlen(expected))
    {
        return mcp_http_reply(request, "401 Unauthorized", "Bearer token required");
    }
    unsigned difference = 0;
    for (size_t i = 0; i < strlen(expected); ++i)
    {
        difference |= (unsigned char)header[i] ^ (unsigned char)expected[i];
    }
    if (difference != 0)
    {
        return mcp_http_reply(request, "401 Unauthorized", "Invalid bearer token");
    }
    if (request->method != HTTP_POST)
    {
        httpd_resp_set_hdr(request, "Allow", "POST");
        return mcp_http_reply(request, "405 Method Not Allowed", "SSE and sessions are not used");
    }
    int64_t now = esp_timer_get_time();
    if (now - s_window_start >= 1000000)
    {
        s_window_start = now;
        s_window_count = 0;
    }
    if (++s_window_count > 10)
    {
        httpd_resp_set_hdr(request, "Retry-After", "1");
        return mcp_http_reply(request, "429 Too Many Requests", "Rate limit exceeded");
    }
    size_t version_len = httpd_req_get_hdr_value_len(request, "MCP-Protocol-Version");
    if (version_len > 0 &&
        (httpd_req_get_hdr_value_str(request, "MCP-Protocol-Version", header, sizeof(header)) != ESP_OK ||
         (strcmp(header, "2025-06-18") != 0 && strcmp(header, "2025-03-26") != 0)))
    {
        return mcp_http_reply(request, "400 Bad Request", "Unsupported MCP protocol version");
    }
    if (httpd_req_get_hdr_value_str(request, "Content-Type", header, sizeof(header)) != ESP_OK ||
        (strcmp(header, "application/json") != 0 && strncmp(header, "application/json;", 17) != 0))
    {
        return mcp_http_reply(request, "415 Unsupported Media Type", "Use application/json");
    }
    if (httpd_req_get_hdr_value_str(request, "Accept", header, sizeof(header)) != ESP_OK ||
        strstr(header, "application/json") == NULL || strstr(header, "text/event-stream") == NULL)
    {
        return mcp_http_reply(request, "406 Not Acceptable", "Accept application/json and text/event-stream");
    }
    if (request->content_len == 0 || request->content_len > 2048)
    {
        return mcp_http_reply(request, "413 Content Too Large", "Message limit: 2048 bytes");
    }
    char *body = malloc(request->content_len + 1);
    if (body == NULL)
    {
        return mcp_http_reply(request, "503 Service Unavailable", "Out of memory");
    }
    size_t received = 0;
    while (received < request->content_len)
    {
        int count = httpd_req_recv(request, body + received, request->content_len - received);
        if (count <= 0)
        {
            free(body);
            /* 接收不完整时关闭 socket，避免后续请求读到残留 body。 */
            httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT, "Incomplete body");
            return ESP_FAIL;
        }
        received += count;
    }
    body[received] = '\0';
    char *response = NULL;
    project_status_t status = project_mcp_process(body, received, &response);
    free(body);
    if (status != PROJECT_OK)
    {
        free(response);
        return mcp_http_reply(request, "503 Service Unavailable", "MCP processing unavailable");
    }
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    esp_err_t err;
    if (response == NULL)
    {
        httpd_resp_set_status(request, "202 Accepted");
        err = httpd_resp_send(request, NULL, 0);
    }
    else
    {
        httpd_resp_set_type(request, "application/json");
        err = httpd_resp_send(request, response, HTTPD_RESP_USE_STRLEN);
    }
    free(response);
    return err;
}
#endif

project_status_t project_mcp_http_start(void)
{
#if CONFIG_PROJECT_MCP_ENABLED
    if (s_server != NULL)
    {
        return PROJECT_ERR_INVALID_STATE;
    }
    if (mcp_load_token() != ESP_OK)
    {
        return PROJECT_ERR_IO;
    }
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = CONFIG_PROJECT_MCP_PORT;
    config.stack_size = 8192;
    config.max_uri_handlers = 3;
    config.max_open_sockets = 3;
    config.recv_wait_timeout = 5;
    config.lru_purge_enable = true;
    if (httpd_start(&s_server, &config) != ESP_OK)
    {
        return PROJECT_ERR_IO;
    }
    const httpd_method_t methods[] = {HTTP_POST, HTTP_GET, HTTP_DELETE};
    for (size_t i = 0; i < sizeof(methods) / sizeof(methods[0]); ++i)
    {
        const httpd_uri_t uri = {
            .uri = "/mcp",
            .method = methods[i],
            .handler = mcp_http_handler,
        };
        if (httpd_register_uri_handler(s_server, &uri) != ESP_OK)
        {
            httpd_stop(s_server);
            s_server = NULL;
            return PROJECT_ERR_IO;
        }
    }
    esp_netif_ip_info_t ip;
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif != NULL && esp_netif_get_ip_info(netif, &ip) == ESP_OK)
    {
        ESP_LOGI(TAG, "MCP URL: http://" IPSTR ":%d/mcp", IP2STR(&ip.ip), config.server_port);
    }
    /* 只在本地串口展示访问凭据，便于用户配置自己的 MCP 客户端。 */
    printf("MCP Authorization: Bearer %s\n", s_token);
    return PROJECT_OK;
#else
    return PROJECT_OK;
#endif
}
