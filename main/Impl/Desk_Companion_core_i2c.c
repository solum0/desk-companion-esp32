/*
 * I2C 适配实现（ESP32）：以 i2cdev 组件作为 I2C0 的总线管理器。
 * Impl 私有器件库（PCA9557）与普通器件（AHT20）共用该管理器，
 * 从而共享同一把总线锁，避免并发访问冲突。
 */
#include "Desk_Companion_core_i2c.h"

#include "Desk_Companion_core_status.h"
#include "driver/gpio.h"
#include "i2cdev.h"

typedef struct
{
    bool used;
    core_i2c_device_t config;
    i2c_dev_t descriptor;
} core_i2c_slot_t;

/* 新驱动在描述符内保存句柄；缓存必须与总线同寿命，不能放在调用栈上。 */
static core_i2c_slot_t s_devices[CONFIG_I2CDEV_MAX_DEVICES_PER_PORT];
static SemaphoreHandle_t s_mutex;

/**
 * @brief 在持有 s_mutex 时查找或创建持久描述符。
 */
static esp_err_t get_descriptor(const core_i2c_device_t *device, i2c_dev_t **descriptor)
{
    if (device == NULL || device->port < 0 || device->port >= I2C_NUM_MAX ||
        !GPIO_IS_VALID_OUTPUT_GPIO(device->sda_pin) ||
        !GPIO_IS_VALID_OUTPUT_GPIO(device->scl_pin) ||
        device->address > 0x7F || device->clock_hz == 0)
    {
        return ESP_ERR_INVALID_ARG;
    }

    core_i2c_slot_t *free_slot = NULL;
    for (size_t i = 0; i < sizeof(s_devices) / sizeof(s_devices[0]); ++i)
    {
        core_i2c_slot_t *slot = &s_devices[i];
        if (!slot->used)
        {
            if (free_slot == NULL)
            {
                free_slot = slot;
            }
            continue;
        }
        if (slot->config.port == device->port && slot->config.address == device->address)
        {
            if (slot->config.sda_pin != device->sda_pin ||
                slot->config.scl_pin != device->scl_pin ||
                slot->config.clock_hz != device->clock_hz)
            {
                return ESP_ERR_INVALID_ARG;
            }
            *descriptor = &slot->descriptor;
            return ESP_OK;
        }
    }
    if (free_slot == NULL)
    {
        return ESP_ERR_NO_MEM;
    }
    free_slot->descriptor = (i2c_dev_t){
        .port = device->port,
        .addr = device->address,
        .cfg = {
            .sda_io_num = device->sda_pin,
            .scl_io_num = device->scl_pin,
            .master.clk_speed = device->clock_hz,
        },
    };
    esp_err_t err = i2c_dev_create_mutex(&free_slot->descriptor);
    if (err == ESP_OK)
    {
        free_slot->config = *device;
        free_slot->used = true;
        *descriptor = &free_slot->descriptor;
    }
    return err;
}

/** @brief 初始化 i2cdev 总线管理器（首次访问设备时真正建立底层总线）。 */
desk_companion_status_t core_i2c_init(void)
{
    if (s_mutex != NULL)
    {
        return DESK_COMPANION_STATUS_OK;
    }
    esp_err_t err = i2cdev_init();
    if (err != ESP_OK)
    {
        return core_status_from_esp(err);
    }
    s_mutex = xSemaphoreCreateMutex();
    return s_mutex != NULL ? DESK_COMPANION_STATUS_OK : DESK_COMPANION_STATUS_NO_MEMORY;
}

/** @brief 写数据到指定从设备（无寄存器地址，纯裸写）。 */
desk_companion_status_t core_i2c_write(const core_i2c_device_t *device, const void *data, size_t length)
{
    if (data == NULL || length == 0 || device == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    if (s_mutex == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(CONFIG_I2CDEV_TIMEOUT)) != pdTRUE)
    {
        return DESK_COMPANION_STATUS_TIMEOUT;
    }
    i2c_dev_t *descriptor = NULL;
    esp_err_t err = get_descriptor(device, &descriptor);
    if (err == ESP_OK)
    {
        err = i2c_dev_write(descriptor, NULL, 0, data, length);
    }
    xSemaphoreGive(s_mutex);
    return core_status_from_esp(err);
}

/** @brief 从指定从设备裸读数据。 */
desk_companion_status_t core_i2c_read(const core_i2c_device_t *device, void *data, size_t length)
{
    if (data == NULL || length == 0 || device == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    if (s_mutex == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(CONFIG_I2CDEV_TIMEOUT)) != pdTRUE)
    {
        return DESK_COMPANION_STATUS_TIMEOUT;
    }
    i2c_dev_t *descriptor = NULL;
    esp_err_t err = get_descriptor(device, &descriptor);
    if (err == ESP_OK)
    {
        err = i2c_dev_read(descriptor, NULL, 0, data, length);
    }
    xSemaphoreGive(s_mutex);
    return core_status_from_esp(err);
}

/** @brief 探测从设备是否应答（不发数据，仅做地址确认）。 */
desk_companion_status_t core_i2c_probe(const core_i2c_device_t *device)
{
    if (device == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    if (s_mutex == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(CONFIG_I2CDEV_TIMEOUT)) != pdTRUE)
    {
        return DESK_COMPANION_STATUS_TIMEOUT;
    }
    i2c_dev_t *descriptor = NULL;
    esp_err_t err = get_descriptor(device, &descriptor);
    if (err == ESP_OK)
    {
        err = i2c_dev_check_present(descriptor);
    }
    xSemaphoreGive(s_mutex);
    return core_status_from_esp(err);
}
