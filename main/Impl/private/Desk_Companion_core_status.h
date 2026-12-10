#ifndef DESK_COMPANION_CORE_STATUS_H
#define DESK_COMPANION_CORE_STATUS_H

#include "esp_err.h"
#include "Desk_Companion_status.h"

/* 原厂错误只在适配实现内部转换，不穿透公开契约。 */

/**
 * @brief 将 esp_err_t 归一化为项目状态码。
 * @note 未列举的错误一律映射为 DESK_COMPANION_STATUS_IO —— 这是有意为之的粗粒度归并。
 */
static inline desk_companion_status_t core_status_from_esp(esp_err_t status)
{
    switch (status)
    {
    case ESP_OK: return DESK_COMPANION_STATUS_OK;
    case ESP_ERR_INVALID_ARG: return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    case ESP_ERR_INVALID_STATE: return DESK_COMPANION_STATUS_INVALID_STATE;
    case ESP_ERR_NO_MEM: return DESK_COMPANION_STATUS_NO_MEMORY;
    case ESP_ERR_TIMEOUT: return DESK_COMPANION_STATUS_TIMEOUT;
    case ESP_ERR_NOT_FOUND: return DESK_COMPANION_STATUS_NOT_FOUND;
    default: return DESK_COMPANION_STATUS_IO;
    }
}

#endif
