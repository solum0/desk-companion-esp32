#pragma once

#include <stddef.h>
#include "project_status.h"

/* arguments 为 JSON 对象；output 写入 JSON 状态或可读错误，回调仅在调用期间使用指针。 */
typedef project_status_t (*project_tool_callback_t)(const char *name, const char *arguments,
                                                   char *output, size_t capacity, void *context);
