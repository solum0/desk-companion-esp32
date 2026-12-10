#pragma once

#include "project_status.h"
#include <stddef.h>

/* 配置存放在独立 device_cfg 分区，固件不包含设备密码。 */
project_status_t project_config_get(const char *key, char *output, size_t capacity);
project_status_t project_config_consume_wifi_seed(void);
