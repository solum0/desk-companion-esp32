/*
 * WS2812B 状态灯公开接口（GPIO12，RMT 驱动，GRB 顺序）。
 * 灯珠数量由 board_pins.h 的 BOARD_WS2812_LED_COUNT 决定。
 */
#if !defined(DESK_COMPANION_WS2812B_H)
#define DESK_COMPANION_WS2812B_H

#include "Desk_Companion_status.h"

/* 公开接口由启动/控制调用方串行调用；呼吸任务在内部独占灯带写入。 */

/** @brief 创建 RMT 灯带对象并熄灭全部灯珠，重复初始化直接返回成功。 */
desk_companion_status_t ws2812b_init(void);

/** @brief 启动全部灯珠同步绿色呼吸，约 2 秒一个周期；需先初始化。 */
desk_companion_status_t ws2812b_start_breathing(void);

/** @brief 停止呼吸并点亮全部灯珠为白色。 */
void ws2812b_on(void);

/** @brief 停止呼吸并熄灭全部灯珠。 */
void ws2812b_off(void);

/** @brief 等待呼吸任务退出，熄灭灯珠并释放 RMT 资源。 */
void ws2812b_deinit(void);


#endif // DESK_COMPANION_WS2812B_H
