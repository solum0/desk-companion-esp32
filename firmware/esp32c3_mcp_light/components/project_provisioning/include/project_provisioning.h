#pragma once

#include <stdbool.h>
#include "project_status.h"

/* Wi-Fi port 完成 NVS、事件循环和 STA 初始化后调用；每次启动仅调用一次。 */
project_status_t project_provisioning_start(void);
bool project_provisioning_is_active(void);
