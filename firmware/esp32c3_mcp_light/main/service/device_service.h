#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "project_tool.h"

project_status_t device_service_start(bool blink_enabled, uint32_t period_ms);
const char *device_service_tools_json(void);
project_status_t device_service_call_tool(const char *name, const char *arguments,
                                         char *output, size_t capacity, void *context);
