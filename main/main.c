/* composition root：启动顺序与协议绑定由私有 bootstrap 实现。 */
#include "Desk_Companion_startup.h"
#include "esp_log.h"

static const char *TAG = "desk_companion";

void app_main(void)
{
    desk_companion_status_t status = desk_companion_startup_start();
    if (status != DESK_COMPANION_STATUS_OK)
    {
        ESP_LOGE(TAG, "Startup failed: status=%d", (int)status);
    }
}
