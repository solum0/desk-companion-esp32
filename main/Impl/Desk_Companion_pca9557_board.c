/*
 * U19 PCA9557 IO 扩展器绑定：管理 LCD 复位、触摸复位、功放使能与摄像头 PWDN/复位。
 *
 * 关键约束：P4（摄像头复位）属于摄像头 2.8V 电源域，输出高电平会越过器件耐压，
 * 因此该位只能作"高阻释放"（配置寄存器切输入，靠 R16 上拉到 2.8V），
 * 而不能走输出锁存器 —— 见 pca9557_board_set() 中的分支处理。
 */
#include "Desk_Companion_pca9557_board.h"

#include "Desk_Companion_board_pins.h"
#include "Desk_Companion_core_gpio.h"
#include "esp_log.h"
#include "pca9557.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define TAG "pca9557_board"
#define PCA_TIMEOUT_MS 100
/* 输出锁存器初值：P2/P3 释放复位，P5 使摄像头掉电，P1 关闭功放。 */
#define PCA_DEFAULT_OUTPUT 0x2C /* P2/P3 释放，P5 使摄像头掉电，P1 关闭功放 */
/* 方向寄存器初值：P0/P4/P6/P7 为输入，P4 由 2.8V 上拉。 */
#define PCA_DEFAULT_CONFIG 0xD1 /* P0/P4/P6/P7 为输入，P4 由 2.8V 上拉 */

/* 串行化所有寄存器写：多个任务（显示/音频/摄像头）会并发操作同一器件。 */
static SemaphoreHandle_t s_mutex;
static i2c_dev_t s_device;
/* 影子寄存器：避免每次读写都回读器件，同时保证 P4 只在配置寄存器中被修改。 */
static uint8_t s_outputs = PCA_DEFAULT_OUTPUT;
static uint8_t s_config = PCA_DEFAULT_CONFIG;

/**
 * @brief 复位并初始化 U19；必须在 board_i2c_init() 之后、其它器件初始化之前调用。
 */
desk_companion_status_t pca9557_board_init(void)
{
    if (s_mutex != NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }

    /* MCU 侧复位脚 GPIO47 拉低再拉高，随后等待器件内部上电稳定。 */
    if (core_gpio_output_init(BOARD_PCA_RESET_GPIO, false) != DESK_COMPANION_STATUS_OK)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    vTaskDelay(pdMS_TO_TICKS(2));
    if (core_gpio_set(BOARD_PCA_RESET_GPIO, true) != DESK_COMPANION_STATUS_OK)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    vTaskDelay(pdMS_TO_TICKS(2));

    /* 先写锁存器，再切换方向，避免背光/功放和摄像头控制脚出现毛刺。 */
    esp_err_t err = pca9557_init_desc(&s_device, PCA9557_BOARD_I2C_ADDRESS,
                                      BOARD_I2C_PORT_NUM, BOARD_I2C_SDA_GPIO,
                                      BOARD_I2C_SCL_GPIO);
    if (err == ESP_OK)
    {
        err = pca9557_port_write(&s_device, PCA_DEFAULT_OUTPUT);
    }
    if (err == ESP_OK)
    {
        err = pca9557_port_set_mode(&s_device, PCA_DEFAULT_CONFIG);
    }
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "U19 init failed: %s", esp_err_to_name(err));
        return DESK_COMPANION_STATUS_IO;
    }

    s_mutex = xSemaphoreCreateMutex();
    if (s_mutex == NULL)
    {
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    s_outputs = PCA_DEFAULT_OUTPUT;
    s_config = PCA_DEFAULT_CONFIG;
    ESP_LOGI(TAG, "U19 PCA9557 ready at 0x%02x", PCA9557_BOARD_I2C_ADDRESS);
    return DESK_COMPANION_STATUS_OK;
}

/**
 * @brief 设置指定控制脚的电平。
 * @param pin  P1..P5（见 pca9557_board_pin_t）。
 * @param high true=高电平；P4 语义为"高阻释放"（靠上拉为高），不是真正输出高。
 */
desk_companion_status_t pca9557_board_set(pca9557_board_pin_t pin, bool high)
{
    if (s_mutex == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    if (pin < PCA9557_PA_CTRL || pin > PCA9557_CAMERA_PWDN)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(PCA_TIMEOUT_MS)) != pdTRUE)
    {
        return DESK_COMPANION_STATUS_TIMEOUT;
    }

    const uint8_t mask = (uint8_t)(1U << pin);
    esp_err_t err;
    if (pin == PCA9557_CAMERA_RESET)
    {
        /*
         * 摄像头 RESET 属于 2.8V 电源域；高电平只通过 R16 提供。
         * 因此该脚改"方向"（输入=高阻释放），而不是写输出锁存器。
         */
        uint8_t config = high ? (uint8_t)(s_config | mask) : (uint8_t)(s_config & ~mask);
        err = pca9557_port_set_mode(&s_device, config);
        if (err == ESP_OK)
        {
            s_config = config;
        }
    }
    else
    {
        /* 其余控制脚直接改输出锁存器位。 */
        uint8_t outputs = high ? (uint8_t)(s_outputs | mask) : (uint8_t)(s_outputs & ~mask);
        err = pca9557_port_write(&s_device, outputs);
        if (err == ESP_OK)
        {
            s_outputs = outputs;
        }
    }

    xSemaphoreGive(s_mutex);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "P%d write failed: %s", (int)pin, esp_err_to_name(err));
        return DESK_COMPANION_STATUS_IO;
    }
    return DESK_COMPANION_STATUS_OK;
}
