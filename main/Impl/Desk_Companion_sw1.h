#if !defined(DESK_COMPANION_SW1_H)
#define DESK_COMPANION_SW1_H

#include "Desk_Companion_status.h"

/*
 * SW1 实体按键公开接口。回调均为无参无返回，调用方自行完成上下文获取。
 */

//函数指针类型  返回类型为void,指针变量为button_callback,指向参数是 void 型的函数
typedef void (*button_callback)(void);

/** @brief 可注册的事件类型（由 sw1_register_callback 按类型分发）。 */
typedef enum
{
    SINGLE_CLICK,
    DOUBLE_CLICK,
    LONG_PRESS,
} sw1_event_t;

/** @brief 初始化按键组件并注册内部事件分发（需先完成板级 I2C/PCA9557 初始化）。 */
desk_companion_status_t sw1_init(void);

/**
 * @brief 为指定事件注册上层回调（传入 NULL 可取消）。
 * 回调在 iot_button 任务上下文执行，应尽快返回。
 */
void sw1_register_callback(sw1_event_t event, button_callback callback);

/** @brief 销毁按钮实例并释放资源。 */
void sw1_deinit(void);

#endif // DESK_COMPANION_SW1_H
