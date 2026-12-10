/* 启动诊断适配：原厂时间、NVS 和任务资源保持私有，器件访问沿用 BSP 接口。 */
#include "desk_companion_diagnostics_port.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Desk_Companion_afe.h"
#include "Desk_Companion_board_pins.h"
#include "Desk_Companion_core_i2c.h"
#include "Desk_Companion_graphics_esp32.h"
#include "Desk_Companion_lmd2718.h"
#include "Desk_Companion_ns4168.h"
#include "Desk_Companion_ov3660.h"
#include "Desk_Companion_pca9557_board.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "desk_diagnostics";
static bool s_cleanup_blocked;
static struct
{
    atomic_bool stop;
    atomic_int status;
    SemaphoreHandle_t done;
    int16_t *input;
    size_t chunk;
} s_feed;

uint32_t desk_diagnostics_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

void desk_diagnostics_delay_ms(uint32_t milliseconds)
{
    vTaskDelay(pdMS_TO_TICKS(milliseconds));
}

bool desk_diagnostics_can_resume(void)
{
    return !s_cleanup_blocked;
}

static desk_companion_status_t diagnostics_i2c(char *detail, size_t capacity)
{
    static const uint8_t addresses[] = {
        PCA9557_BOARD_I2C_ADDRESS, 0x15, BOARD_AHT20_I2C_ADDRESS, BOARD_QMI8658A_I2C_ADDRESS,
    };
    static const char *const names[] = {"PCA9557", "CST816D", "AHT20", "QMI8658A"};
    for (size_t index = 0; index < sizeof(addresses); ++index)
    {
        const core_i2c_device_t device = {
            .port = BOARD_I2C_PORT_NUM, .sda_pin = BOARD_I2C_SDA_GPIO,
            .scl_pin = BOARD_I2C_SCL_GPIO, .address = addresses[index], .clock_hz = 100000,
        };
        desk_companion_status_t status = core_i2c_probe(&device);
        if (status != DESK_COMPANION_STATUS_OK)
        {
            snprintf(detail, capacity, "%s 地址 0x%02x 未应答 (%d)", names[index], addresses[index], status);
            return status;
        }
    }
    snprintf(detail, capacity, "4 个板载器件地址应答正常");
    return DESK_COMPANION_STATUS_OK;
}

static desk_companion_status_t diagnostics_camera(char *detail, size_t capacity)
{
    desk_companion_status_t status = ov3660_init();
    if (status != DESK_COMPANION_STATUS_OK)
    {
        snprintf(detail, capacity, "OV3660 未检测到或初始化失败 (%d)", status);
        return status;
    }
    for (unsigned index = 0; index < 3; ++index)
    {
        ov3660_frame_t frame = {0};
        status = ov3660_capture(&frame);
        if (status == DESK_COMPANION_STATUS_OK &&
            (frame.data == NULL || frame.width != 240 || frame.height != 320 || frame.length != 240 * 320 * 2))
        {
            status = DESK_COMPANION_STATUS_IO;
        }
        ov3660_release_frame(&frame);
        if (status != DESK_COMPANION_STATUS_OK)
        {
            break;
        }
    }
    ov3660_deinit();
    snprintf(detail, capacity, status == DESK_COMPANION_STATUS_OK ?
             "PID 正确，3 帧 RGB565 图像有效" : "OV3660 取帧失败或图像长度异常");
    return status;
}

static desk_companion_status_t diagnostics_microphone(char *detail, size_t capacity)
{
    desk_companion_status_t status = lmd2718_init();
    if (status != DESK_COMPANION_STATUS_OK)
    {
        snprintf(detail, capacity, "麦克风采集初始化失败 (%d)", status);
        return status;
    }
    uint32_t previous = 0, gaps = 0;
    int16_t minimum = INT16_MAX, maximum = INT16_MIN;
    uint32_t started = desk_diagnostics_now_ms();
    unsigned frames = 0;
    while (frames < 100 && desk_diagnostics_now_ms() - started < 2500)
    {
        lmd2718_frame_t frame;
        status = lmd2718_read_frame(&frame, 200);
        if (status != DESK_COMPANION_STATUS_OK)
        {
            break;
        }
        if (previous != 0)
        {
            gaps += frame.sequence - previous - 1;
        }
        previous = frame.sequence;
        for (size_t sample = 0; sample < LMD2718_FRAME_SAMPLES; ++sample)
        {
            if (frame.samples[sample] < minimum)
            {
                minimum = frame.samples[sample];
            }
            if (frame.samples[sample] > maximum)
            {
                maximum = frame.samples[sample];
            }
        }
        ++frames;
    }
    lmd2718_deinit();
    if (frames != 100 || gaps > 10)
    {
        status = DESK_COMPANION_STATUS_TIMEOUT;
    }
    else if (minimum == maximum)
    {
        /* 静音环境仍有 ADC 底噪；恒定 PCM（包括全零）不能判为拾音正常。 */
        status = DESK_COMPANION_STATUS_FAILURE;
    }
    ESP_LOGI(TAG, "MIC frames=%u gaps=%lu range=%d..%d elapsed=%lu ms", frames,
             (unsigned long)gaps, minimum, maximum, (unsigned long)(desk_diagnostics_now_ms() - started));
    snprintf(detail, capacity, status == DESK_COMPANION_STATUS_OK ?
             "100 帧 PCM 连续且有变化，本地语音链路继续检查" : "麦克风采样中断、丢帧过多或 PCM 恒定");
    return status;
}

static void diagnostics_feed_task(void *argument)
{
    (void)argument;
    size_t used = 0;
    while (!atomic_load(&s_feed.stop))
    {
        lmd2718_frame_t frame;
        desk_companion_status_t status = lmd2718_read_frame(&frame, 200);
        if (status != DESK_COMPANION_STATUS_OK)
        {
            atomic_store(&s_feed.status, status);
            break;
        }
        for (size_t sample = 0; sample < LMD2718_FRAME_SAMPLES; ++sample)
        {
            s_feed.input[used * 2] = frame.samples[sample];
            s_feed.input[used * 2 + 1] = 0;
            if (++used == s_feed.chunk)
            {
                status = desk_companion_afe_feed(s_feed.input);
                used = 0;
                if (status != DESK_COMPANION_STATUS_OK)
                {
                    atomic_store(&s_feed.status, status);
                    atomic_store(&s_feed.stop, true);
                    break;
                }
            }
        }
    }
    xSemaphoreGive(s_feed.done);
    vTaskDelete(NULL);
}

static desk_companion_status_t diagnostics_afe(char *detail, size_t capacity)
{
    desk_companion_status_t status = desk_companion_afe_init(&s_feed.chunk);
    if (status != DESK_COMPANION_STATUS_OK)
    {
        snprintf(detail, capacity, "语音模型缺失或 AFE 初始化失败 (%d)", status);
        return status;
    }
    status = lmd2718_init();
    bool microphone_ready = status == DESK_COMPANION_STATUS_OK;
    unsigned outputs = 0;
    if (microphone_ready)
    {
        s_feed.input = calloc(s_feed.chunk * 2, sizeof(int16_t));
        s_feed.done = xSemaphoreCreateBinary();
        atomic_store(&s_feed.stop, false);
        atomic_store(&s_feed.status, DESK_COMPANION_STATUS_OK);
        if (s_feed.input == NULL || s_feed.done == NULL ||
            xTaskCreate(diagnostics_feed_task, "self_test_feed", 4096, NULL, 5, NULL) != pdPASS)
        {
            status = DESK_COMPANION_STATUS_NO_MEMORY;
        }
        else
        {
            uint32_t started = desk_diagnostics_now_ms();
            status = DESK_COMPANION_STATUS_TIMEOUT;
            while (desk_diagnostics_now_ms() - started < 3000 && outputs < 20)
            {
                const int16_t *samples = NULL;
                size_t count = 0;
                bool wake = false;
                desk_companion_status_t fetched = desk_companion_afe_fetch(&samples, &count, &wake, 100);
                if (fetched == DESK_COMPANION_STATUS_OK && samples != NULL && count > 0)
                {
                    ++outputs;
                }
                else if (fetched != DESK_COMPANION_STATUS_TIMEOUT)
                {
                    status = fetched;
                    break;
                }
                if (atomic_load(&s_feed.status) != DESK_COMPANION_STATUS_OK)
                {
                    status = atomic_load(&s_feed.status);
                    break;
                }
            }
            if (outputs == 20)
            {
                status = DESK_COMPANION_STATUS_OK;
            }
            atomic_store(&s_feed.stop, true);
            if (xSemaphoreTake(s_feed.done, pdMS_TO_TICKS(2000)) != pdTRUE)
            {
                /* 不能删除正在 feed 的任务后释放 AFE；保留全部引用并阻止业务启动。 */
                s_cleanup_blocked = true;
                snprintf(detail, capacity, "AFE 采集任务退出超时，资源保留");
                return DESK_COMPANION_STATUS_TIMEOUT;
            }
        }
    }
    if (microphone_ready)
    {
        lmd2718_deinit();
    }
    desk_companion_afe_deinit();
    free(s_feed.input);
    s_feed.input = NULL;
    if (s_feed.done != NULL)
    {
        vSemaphoreDelete(s_feed.done);
        s_feed.done = NULL;
    }
    ESP_LOGI(TAG, "AFE outputs=%u status=%d; local test, no server required", outputs, status);
    snprintf(detail, capacity, status == DESK_COMPANION_STATUS_OK ?
             "模型加载正常，20 块 AFE 输出有效" : "AFE 无有效输出或本地采集失败");
    return status;
}

static desk_companion_status_t diagnostics_speaker(char *detail, size_t capacity)
{
    desk_companion_status_t status = ns4168_init();
    if (status == DESK_COMPANION_STATUS_OK)
    {
        status = ns4168_open();
        if (status == DESK_COMPANION_STATUS_OK)
        {
            int16_t silence[240] = {0};
            status = ns4168_write((const uint8_t *)silence, sizeof(silence));
        }
        ns4168_deinit();
    }
    snprintf(detail, capacity, status == DESK_COMPANION_STATUS_OK ?
             "I2S 写入正常，实际发声待专项验证" : "功放控制或 I2S 写入失败");
    return status;
}

static desk_companion_status_t diagnostics_storage(char *detail, size_t capacity)
{
    nvs_handle_t handle;
    esp_err_t error = nvs_open("self_test", NVS_READWRITE, &handle);
    if (error == ESP_OK)
    {
        uint32_t expected = desk_diagnostics_now_ms(), actual = 0;
        error = nvs_set_u32(handle, "scratch", expected);
        if (error == ESP_OK)
        {
            error = nvs_commit(handle);
        }
        if (error == ESP_OK)
        {
            error = nvs_get_u32(handle, "scratch", &actual);
        }
        if (error == ESP_OK && actual != expected)
        {
            error = ESP_FAIL;
        }
        esp_err_t cleanup = nvs_erase_key(handle, "scratch");
        if (cleanup == ESP_OK)
        {
            cleanup = nvs_commit(handle);
        }
        if (error == ESP_OK)
        {
            error = cleanup;
        }
        nvs_close(handle);
    }
    if (error == ESP_OK)
    {
        error = nvs_flash_init_partition("reminders");
        if (error == ESP_OK)
        {
            nvs_stats_t stats;
            error = nvs_get_stats("reminders", &stats);
            esp_err_t cleanup = nvs_flash_deinit_partition("reminders");
            if (error == ESP_OK)
            {
                error = cleanup;
            }
        }
    }
    snprintf(detail, capacity, error == ESP_OK ? "NVS 读写及提醒分区正常" : "NVS 读写或提醒分区检查失败");
    return error == ESP_OK ? DESK_COMPANION_STATUS_OK : DESK_COMPANION_STATUS_IO;
}

desk_companion_status_t desk_diagnostics_check(desk_diagnostic_item_t item,
                                               char *detail, size_t capacity)
{
    if (detail == NULL || capacity == 0 || s_cleanup_blocked)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    switch (item)
    {
        case DESK_DIAGNOSTIC_DISPLAY:
        {
            desk_companion_status_t status = graphics_esp32_check_refresh();
            snprintf(detail, capacity, status == DESK_COMPANION_STATUS_OK ?
                     "屏幕 DMA 刷新完成，触摸由 I2C 检查" : "屏幕未初始化或刷新未完成");
            return status;
        }
        case DESK_DIAGNOSTIC_I2C:
            return diagnostics_i2c(detail, capacity);
        case DESK_DIAGNOSTIC_CAMERA:
            return diagnostics_camera(detail, capacity);
        case DESK_DIAGNOSTIC_MICROPHONE:
            return diagnostics_microphone(detail, capacity);
        case DESK_DIAGNOSTIC_AFE:
            return diagnostics_afe(detail, capacity);
        case DESK_DIAGNOSTIC_SPEAKER:
            return diagnostics_speaker(detail, capacity);
        case DESK_DIAGNOSTIC_STORAGE:
            return diagnostics_storage(detail, capacity);
        default:
            return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
}
