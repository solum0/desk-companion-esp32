#include "service/device_service.h"
#include "project_ws2812.h"
#include "project_wifi.h"
#include "project_mqtt5.h"
#include "project_mcp.h"
#include <stdlib.h>
#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "blink_app";

static void app_require(project_status_t status, const char *name)
{
    if (status != PROJECT_OK)
    {
        ESP_LOGE(TAG, "%s failed, project status %d", name, status);
        abort();
    }
}

void app_main(void)
{
    /* 启动边界只编排组件；硬件、配网、协议和业务各自维护生命周期。 */
    app_require(project_ws2812_init(), "WS2812");
    app_require(device_service_start(CONFIG_PROJECT_INITIAL_BLINK, CONFIG_BLINK_PERIOD), "Device service");
    const project_mcp_config_t mcp = {
        .server_name = "esp32c3_mcp_light",
        .tools_json = device_service_tools_json(),
        .call_tool = device_service_call_tool,
    };
    app_require(project_mcp_init(&mcp), "MCP protocol");
    app_require(project_wifi_start(), "Wi-Fi / BLE provisioning");
    app_require(project_wifi_wait_connected(UINT32_MAX), "Wi-Fi connection");
    project_status_t status = project_mqtt5_start(device_service_call_tool, NULL);
    if (status != PROJECT_OK)
    {
        ESP_LOGE(TAG, "MQTT startup failed, project status %d", status);
    }
    app_require(project_mcp_http_start(), "MCP HTTP");
    ESP_LOGI(TAG, "Device ready");
}
