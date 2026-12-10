#ifndef DESK_COMPANION_CORE_I2C_H
#define DESK_COMPANION_CORE_I2C_H

#include <stddef.h>
#include <stdint.h>
#include "Desk_Companion_status.h"

/* 与 Impl 器件库共用总线管理器；启动入口中仅初始化一次。 */

/**
 * @brief I2C 设备描述（使用标准 C 类型，不暴露 MCU 句柄）。
 */
typedef struct
{
    int port;        /**< I2C 端口号。 */
    int sda_pin;     /**< SDA 引脚。 */
    int scl_pin;     /**< SCL 引脚。 */
    uint8_t address; /**< 7 位从机地址。 */
    uint32_t clock_hz; /**< 总线速率（常用 100 kHz）。 */
} core_i2c_device_t;

/** @brief 初始化 I2C 总线管理器。 */
desk_companion_status_t core_i2c_init(void);

/** @brief 裸写（不带寄存器地址）。 */
desk_companion_status_t core_i2c_write(const core_i2c_device_t *device, const void *data, size_t length);

/** @brief 裸读（不带寄存器地址）。 */
desk_companion_status_t core_i2c_read(const core_i2c_device_t *device, void *data, size_t length);

/** @brief 探测从机是否应答。 */
desk_companion_status_t core_i2c_probe(const core_i2c_device_t *device);

#endif
