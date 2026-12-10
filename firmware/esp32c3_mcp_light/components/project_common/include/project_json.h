#pragma once

#include <stddef.h>
#include "cJSON.h"

/* 限制嵌套深度，禁止尾随数据；调用者使用 cJSON_Delete 释放。 */
cJSON *project_json_parse(const char *text, size_t length);
