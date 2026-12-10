#ifndef DESK_COMPANION_AHT20_H
#define DESK_COMPANION_AHT20_H

#include "Desk_Companion_status.h"

/** @brief 初始化 AHT20；需先调用 board_i2c_init()，不创建周期任务。 */
desk_companion_status_t aht20_init(void);

/** @brief 阻塞读取一次温度（摄氏度）和湿度（百分比）；测量间隔应至少 2 秒。 */
desk_companion_status_t aht20_read_measurement(float *temperature, float *humidity);

/** @brief 清除本地初始化状态，不释放共用 I2C 总线。 */
void aht20_deinit(void);

#endif
