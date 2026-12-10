#ifndef DESK_COMPANION_QMI8658A_H
#define DESK_COMPANION_QMI8658A_H

#include "Desk_Companion_status.h"

/**
 * @brief 探测板载 QMI8658A 的地址 ACK，需先完成板级 I2C 初始化。
 * @note 仅验证器件应答，不配置传感器，也不代表角速度测量自检通过。
 */
desk_companion_status_t qmi8658a_probe(void);

#endif
