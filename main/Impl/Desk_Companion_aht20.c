/* AHT20 温湿度传感器：I2C0（0x38），仅提供按需测量接口。 */
#include "Desk_Companion_aht20.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "Desk_Companion_board_pins.h"
#include "Desk_Companion_core_i2c.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* 触发测量后等待转换完成的典型时间。 */
#define AHT20_MEASURE_WAIT_MS 80
/* 忙信号重试次数与重试间隔（合计最多约 100 ms）。 */
#define AHT20_BUSY_RETRY_COUNT 10
#define AHT20_BUSY_RETRY_DELAY_MS 10

static bool s_initialized;
/* 器件描述为常量：地址与总线参数在运行期不变。 */
static const core_i2c_device_t s_device = {
    .port = BOARD_I2C_PORT_NUM,
    .sda_pin = BOARD_I2C_SDA_GPIO,
    .scl_pin = BOARD_I2C_SCL_GPIO,
    .address = BOARD_AHT20_I2C_ADDRESS,
    .clock_hz = 100000,
};

/** @brief 向 AHT20 写入命令字节序列。 */
static desk_companion_status_t aht20_send_command(const uint8_t *command, size_t length)
{
    return core_i2c_write(&s_device, command, length);
}

/**
 * @brief 执行一次测量并换算为摄氏温度与百分比湿度。
 *
 * 流程：发 0xAC 0x33 0x00 触发 -> 等待 -> 轮询忙标志 -> 解析 6 字节结果。
 * 湿度 20 bit（RH=raw/2^20*100），温度 20 bit（℃=raw/2^20*200-50）。
 */
desk_companion_status_t aht20_read_measurement(float *temperature, float *humidity)
{
    if (temperature == NULL || humidity == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    if (!s_initialized)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    static const uint8_t measure_command[] = {0xAC, 0x33, 0x00};
    uint8_t data[6] = {0};

    desk_companion_status_t err = aht20_send_command(measure_command, sizeof(measure_command));
    if (err != DESK_COMPANION_STATUS_OK)
    {
        return err;
    }

    vTaskDelay(pdMS_TO_TICKS(AHT20_MEASURE_WAIT_MS));

    for (int retry = 0; retry < AHT20_BUSY_RETRY_COUNT; retry++)
    {
        err = core_i2c_read(&s_device, data, sizeof(data));
        if (err != DESK_COMPANION_STATUS_OK)
        {
            return err;
        }

        if ((data[0] & 0x80) == 0)
        {
            break;
        }

        if (retry == AHT20_BUSY_RETRY_COUNT - 1)
        {
            return DESK_COMPANION_STATUS_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(AHT20_BUSY_RETRY_DELAY_MS));
    }

    /*
     * 解析 6 字节返回值：byte0 bit7 为忙标志；湿度占 byte1~3 高 20 bit；
     * 温度占 byte3 低 4 bit 与 byte4~5，两者在 byte3 上拼接。
     */
    uint32_t raw_humidity = ((uint32_t)data[1] << 16) |
                            ((uint32_t)data[2] << 8) |
                            data[3];
    raw_humidity >>= 4;

    uint32_t raw_temperature = (((uint32_t)data[3] & 0x0F) << 16) |
                                ((uint32_t)data[4] << 8) |
                                data[5];

    *humidity = (raw_humidity * 100.0f) / 1048576.0f;   /* 2^20 满量程对应 100%RH */
    *temperature = (raw_temperature * 200.0f / 1048576.0f) - 50.0f; /* -50~150℃ */
    return DESK_COMPANION_STATUS_OK;
}

/** @brief 发送初始化命令 0xBE 0x08 0x00 复位状态寄存器。 */
static desk_companion_status_t aht20_reset_register(void)
{
    static const uint8_t initialize_command[] = {0xBE, 0x08, 0x00};
    desk_companion_status_t err = aht20_send_command(initialize_command, sizeof(initialize_command));
    if (err == DESK_COMPANION_STATUS_OK)
    {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return err;
}

desk_companion_status_t aht20_init(void)
{
    if (s_initialized)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    desk_companion_status_t status = aht20_reset_register();
    if (status == DESK_COMPANION_STATUS_OK)
    {
        s_initialized = true;
    }
    return status;
}

void aht20_deinit(void)
{
    s_initialized = false;
}
