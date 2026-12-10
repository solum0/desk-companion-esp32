#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "project_status.h"

project_status_t project_wifi_start(void);
/* UINT32_MAX 表示一直等待，掉线时自动重连。 */
project_status_t project_wifi_wait_connected(uint32_t timeout_ms);
bool project_wifi_is_connected(void);
/* 清除 Wi-Fi 凭据并重启进入 BLE 配网，保留二维码身份和其他 NVS 数据。 */
project_status_t project_wifi_reset_credentials(void);
