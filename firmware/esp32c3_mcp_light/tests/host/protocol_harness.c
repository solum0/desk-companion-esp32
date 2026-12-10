#include "project_mcp.h"
#include "project_wifi.h"
#include "project_ws2812.h"
#include "service/device_service.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool project_wifi_is_connected(void)
{
    return true;
}

project_status_t project_ws2812_set_rgb(uint8_t red, uint8_t green, uint8_t blue,
                                      uint8_t brightness)
{
    (void)green;
    (void)blue;
    (void)brightness;
    /* red=13 用于验证真实业务代码将硬件故障传给 MCP isError。 */
    return red == 13 ? PROJECT_ERR_IO : PROJECT_OK;
}

int main(void)
{
    if (device_service_start(false, 1000) != PROJECT_OK)
    {
        return 1;
    }
    const project_mcp_config_t config = {
        .server_name = "test_light",
        .tools_json = device_service_tools_json(),
        .call_tool = device_service_call_tool,
    };
    if (project_mcp_init(&config) != PROJECT_OK)
    {
        return 2;
    }
    char line[4096];
    while (fgets(line, sizeof(line), stdin) != NULL)
    {
        size_t length = strlen(line);
        if (length > 0 && line[length - 1] == '\n')
        {
            --length;
        }
        char *response = NULL;
        project_status_t status = project_mcp_process(line, length, &response);
        if (status != PROJECT_OK)
        {
            free(response);
            return 3;
        }
        puts(response != NULL ? response : "null");
        fflush(stdout);
        free(response);
    }
    return 0;
}
