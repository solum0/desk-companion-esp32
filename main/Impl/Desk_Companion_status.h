#ifndef DESK_COMPANION_STATUS_H
#define DESK_COMPANION_STATUS_H

/* Impl 共用状态码，不依赖业务、MCU 或 RTOS。 */

/**
 * @brief 项目统一状态码。
 *
 * 约定：0 表示成功，负值表示失败；各层只使用本枚举，不向上层泄漏 esp_err_t 等原厂类型。
 * 语义划分偏粗（多数 IO 故障统一为 DESK_COMPANION_STATUS_IO），目的是避免上层做无意义的精确判断。
 */
typedef enum
{
    DESK_COMPANION_STATUS_OK = 0,              /**< 成功。 */
    DESK_COMPANION_STATUS_INVALID_ARGUMENT = -1, /**< 参数为空、越界或格式非法。 */
    DESK_COMPANION_STATUS_INVALID_STATE = -2,  /**< 状态不允许（如未初始化即使用、重复初始化）。 */
    DESK_COMPANION_STATUS_NO_MEMORY = -3,      /**< 内存或任务创建失败。 */
    DESK_COMPANION_STATUS_TIMEOUT = -4,        /**< 等待锁、I/O 或总线超时。 */
    DESK_COMPANION_STATUS_NOT_FOUND = -5,      /**< 目标器件或文件不存在。 */
    DESK_COMPANION_STATUS_IO = -6,             /**< 底层收发、挂载或写入失败。 */
    DESK_COMPANION_STATUS_FAILURE = -7,        /**< 其它未分类失败。 */
} desk_companion_status_t;

#endif
