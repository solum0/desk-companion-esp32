/*
 * SW1（GPIO0）按键：基于 espressif/button 组件的单击/双击/长按识别。
 * 上层通过 sw1_register_callback() 注册回调，本文件不反向依赖 App/Middleware。
 */
#include "Desk_Companion_sw1.h"
#include "Desk_Companion_status.h"
#include <assert.h>
#include <stdint.h>
#include "iot_button.h"
#include "button_gpio.h"
#include "Desk_Companion_board_pins.h"
#include "esp_log.h"

#define TAG "sw1"
#define BUTTON_PIN BOARD_KEY_GPIO

// 按钮组件的句柄
static button_handle_t button_handle = NULL;

// 定义三个静态函数指针，用于存储上层应用注册进来的回调函数

static button_callback double_click_cb = NULL;
static button_callback long_press_cb = NULL;
static button_callback single_click_cb = NULL;

//自定义回调函数的执行，根据传入的事件类型调用对应的上层回调函数
//usr_data 承载的是 sw1_event_t 枚举值（以 uintptr_t 形式传入）
static void general_button_cb(void *button_handle, void *usr_data)
{
    (void)button_handle;
    sw1_event_t event = (sw1_event_t)(uintptr_t)usr_data;
    ESP_LOGI(TAG, "GPIO%d button event: %d", BUTTON_PIN, (int)event);

    switch (event)
    {
    case SINGLE_CLICK:
        // 单击通知已注册的调用方，回调应尽快返回。
        if (single_click_cb)
        {
            single_click_cb();
        }
        break;

    case DOUBLE_CLICK:                  //执行被传入的函数
        if (double_click_cb)
        {
            double_click_cb();
        }
        break;
    case LONG_PRESS:
        /*
         * 长按事件在"按下达到 long_press_time 的瞬间"触发一次（不是持续触发），
         * 因此适合做模式切换，不适合做音量连击。
         */
        if (long_press_cb)
        {
            long_press_cb();
        }
        break;
    default:
        break;
    }
}

/**
 * @brief 初始化 GPIO0 按键并注册三类事件分发。
 *
 * 回调实际在 iot_button 的任务中执行，耗时操作应转投其它任务。
 */
desk_companion_status_t sw1_init(void)
{
    
    button_config_t btn_cfg = {   //按下按键的时长设置
        .short_press_time = 100,
        .long_press_time = 750,
    };
    button_gpio_config_t gpio_cfg = {       //gpio设置
        .gpio_num = BUTTON_PIN,
        .active_level = 0,                  // GPIO0 外部上拉，按下时低电平有效
        .enable_power_save = false,         // 与触摸组件共用 GPIO ISR 服务，按键使用组件轮询
        .disable_pull = true,               //使用原理图中的外部上拉
    };
    ESP_ERROR_CHECK(iot_button_new_gpio_device(&btn_cfg, &gpio_cfg, &button_handle));
    assert(button_handle);

    //1. 按钮句柄 2. 按钮事件类型 3. 事件参数(通常为NULL)，在触发回调时传递给回调函数
    //4. 回调函数
    //5. 传递给回调函数的自定义参数
    //为一个指定的按键事件注册一个回调函数
    ESP_ERROR_CHECK(iot_button_register_cb(button_handle, BUTTON_SINGLE_CLICK, NULL,
                                           general_button_cb, (void *)SINGLE_CLICK));
    ESP_ERROR_CHECK(iot_button_register_cb(button_handle, BUTTON_DOUBLE_CLICK, NULL,
                                           general_button_cb, (void *)DOUBLE_CLICK));
    ESP_ERROR_CHECK(iot_button_register_cb(button_handle, BUTTON_LONG_PRESS_START, NULL,
                                           general_button_cb, (void *)LONG_PRESS));
    return DESK_COMPANION_STATUS_OK;
}


//注册按键事件回调函数
void sw1_register_callback(sw1_event_t event, button_callback callback)
{
//将传入的函数指针存储到对应的静态变量中
    switch (event)
    {
    case SINGLE_CLICK:
        single_click_cb = callback;
        break;
    case DOUBLE_CLICK:
        double_click_cb = callback;
        break;
    case LONG_PRESS:
        long_press_cb = callback;
        break;
    default:
        break;
    }
}

//销毁按钮实例，释放资源
void sw1_deinit(void)
{
    ESP_ERROR_CHECK(iot_button_delete(button_handle));
}
