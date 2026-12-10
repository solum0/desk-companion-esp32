/*
 * OV3660 摄像头绑定：使用 esp32-camera 组件驱动 FPC3 上的传感器。
 * SCCB、DMA 和帧缓冲由组件管理，本文件只做板级绑定与 PID 校验。
 */
#include "Desk_Companion_ov3660.h"

#include <stdbool.h>

#include "Desk_Companion_board_pins.h"
#include "Desk_Companion_pca9557_board.h"
#include "esp_camera.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#define TAG "ov3660"
#define CAMERA_XCLK_FREQUENCY_HZ 20000000
#define CAMERA_CAPTURE_WIDTH 240
#define CAMERA_CAPTURE_HEIGHT 320
#define CAMERA_CAPTURE_BYTES (CAMERA_CAPTURE_WIDTH * CAMERA_CAPTURE_HEIGHT * 2)

static bool s_initialized = false;
static bool s_fast_clock_active = false;
static bool s_force_default_clock = false;
static unsigned s_sysclk_hz = 20000000;
static unsigned s_pclk_hz = 10000000;

static int camera_configure_banding(sensor_t *sensor)
{
    if (!s_fast_clock_active)
    {
        return 0;
    }
    if (sensor->get_reg == NULL || sensor->set_reg == NULL)
    {
        return -1;
    }
    int hts = sensor->get_reg(sensor, 0x380c, 0xffff);
    int vts = sensor->get_reg(sensor, 0x380e, 0xffff);
    if (hts <= 0 || vts <= 0)
    {
        return -1;
    }
    /* PLL 调整后，防频闪步长也要按新的行周期计算。
     * 50/60 Hz 光源对应 10/8.33 ms，步长四舍五入到整行；
     * 每帧最大步数向下取整，确保完整曝光步长不超过当前 VTS。
     * 保持上游光源选择、自动曝光/增益和夜间模式设置。 */
    unsigned period_50 = (unsigned)hts * 100;
    unsigned period_60 = (unsigned)hts * 120;
    unsigned band_50 = (s_sysclk_hz + period_50 / 2) / period_50;
    unsigned band_60 = (s_sysclk_hz + period_60 / 2) / period_60;
    if (band_50 == 0 || band_50 > 0x3ff || band_60 == 0 || band_60 > 0x3ff)
    {
        return -1;
    }
    unsigned maximum_50 = (unsigned)vts / band_50;
    unsigned maximum_60 = (unsigned)vts / band_60;
    if (maximum_50 == 0 || maximum_50 > 0x3f || maximum_60 == 0 || maximum_60 > 0x3f)
    {
        return -1;
    }
    const int addresses[] = {0x3a08, 0x3a0a, 0x3a0e, 0x3a0d};
    const int masks[] = {0x3ff, 0x3ff, 0x3f, 0x3f};
    const int values[] = {(int)band_50, (int)band_60, (int)maximum_50, (int)maximum_60};
    for (unsigned index = 0; index < 4; ++index)
    {
        if (sensor->set_reg(sensor, addresses[index], masks[index], values[index]) != 0 ||
            sensor->get_reg(sensor, addresses[index], masks[index]) != values[index])
        {
            return -1;
        }
    }
    ESP_LOGI(TAG, "Banding readback: 50Hz=%u lines x %u, 60Hz=%u lines x %u; HTS=%d VTS=%d",
             band_50, maximum_50, band_60, maximum_60, hts, vts);
    return 0;
}

/**
 * @brief 上电复位并初始化 FPC3 上的 OV3660，输出 RGB565 240x320 图像。
 *
 * 依赖 pca9557_board_init() 与 board_i2c_init() 已完成。
 */
static desk_companion_status_t camera_init(bool monitor_mode)
{
    if (s_initialized)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    TickType_t started = xTaskGetTickCount();
    s_fast_clock_active = false;
    s_sysclk_hz = 20000000;
    s_pclk_hz = 10000000;

    /*
     * PWDN 高有效；复位脚通过 PCA9557 高阻释放到摄像头的 2.8V 电源域。
     * 时序：先拉 PWDN 置位（掉电）5 ms，再释放复位并上电，等待 10 ms 稳定。
     */
    if (pca9557_board_set(PCA9557_CAMERA_PWDN, true) != DESK_COMPANION_STATUS_OK ||
        pca9557_board_set(PCA9557_CAMERA_RESET, false) != DESK_COMPANION_STATUS_OK)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    vTaskDelay(pdMS_TO_TICKS(5));
    if (pca9557_board_set(PCA9557_CAMERA_PWDN, false) != DESK_COMPANION_STATUS_OK ||
        pca9557_board_set(PCA9557_CAMERA_RESET, true) != DESK_COMPANION_STATUS_OK)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    vTaskDelay(pdMS_TO_TICKS(10));

    camera_config_t config = {
        /* PWDN/RESET 已由 PCA9557 控制，故驱动侧填 -1 避免重复操作。 */
        .pin_pwdn = -1,
        .pin_reset = -1,
        .pin_xclk = BOARD_CAM_XCLK_GPIO,
        /* SCCB 与板载器件共用已初始化的 I2C0，不重复安装驱动。 */
        .pin_sccb_sda = -1,
        .pin_sccb_scl = -1,
        .sccb_i2c_port = BOARD_I2C_PORT_NUM,
        .pin_d7 = BOARD_CAM_D7_GPIO,
        .pin_d6 = BOARD_CAM_D6_GPIO,
        .pin_d5 = BOARD_CAM_D5_GPIO,
        .pin_d4 = BOARD_CAM_D4_GPIO,
        .pin_d3 = BOARD_CAM_D3_GPIO,
        .pin_d2 = BOARD_CAM_D2_GPIO,
        .pin_d1 = BOARD_CAM_D1_GPIO,
        .pin_d0 = BOARD_CAM_D0_GPIO,
        .pin_vsync = BOARD_CAM_VSYNC_GPIO,
        .pin_href = BOARD_CAM_HREF_GPIO,
        .pin_pclk = BOARD_CAM_PCLK_GPIO,
        .xclk_freq_hz = CAMERA_XCLK_FREQUENCY_HZ,
        .ledc_timer = LEDC_TIMER_0,
        .ledc_channel = LEDC_CHANNEL_0,
        /* 传感器直接输出竖向帧，预览仅旋转像素，不再裁剪或放大。 */
        .pixel_format = monitor_mode ? PIXFORMAT_JPEG : PIXFORMAT_RGB565,
        .frame_size = monitor_mode ? FRAMESIZE_QVGA : FRAMESIZE_240X320,
        .jpeg_quality = monitor_mode ? 20 : 12,
        /* 三帧分别用于转换、待取和 DMA 采集，避免转换期间无空闲帧而漏掉 VSYNC。
         * 额外帧仅占 PSRAM，内部 DMA 缓冲仍由所有帧共用。 */
        .fb_count = 3,
        /* 帧缓冲放 PSRAM，内部 DRAM 留给 DMA 描述符与 I2S 播放缓冲。 */
        .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_LATEST,
    };

    if (monitor_mode && esp_camera_get_psram_mode())
    {
        /* JPEG 也经过内部 DMA 环形缓冲，避免本板直写 PSRAM 时字节丢失。
         * 未初始化时接口先保存模式，再返回 INVALID_STATE。 */
        (void)esp_camera_set_psram_mode(false);
    }
    esp_err_t err = esp_camera_init(&config);
    if (err == ESP_OK && !monitor_mode && esp_camera_get_psram_mode())
    {
        /* 本板 RGB565 直写 PSRAM 在连续采集时出现局部字节错位。
         * 帧仍存 PSRAM，但采集先经过内部 DMA 缓冲，再由驱动复制。
         * 使用组件公开重配置接口，避免修改组件管理器下载的驱动。 */
        err = esp_camera_set_psram_mode(false);
    }
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "OV3660 init failed: %s (0x%x)", esp_err_to_name(err), (unsigned)err);
        /* 初始化失败也要把摄像头重新置为掉电，避免后续误判为已就绪。 */
        (void)pca9557_board_set(PCA9557_CAMERA_PWDN, true);
        return err == ESP_ERR_CAMERA_NOT_DETECTED
                   ? DESK_COMPANION_STATUS_NOT_FOUND
                   : DESK_COMPANION_STATUS_IO;
    }

    /*
     * 校验传感器 PID：初始化成功不代表型号正确（同一 SCCB 总线上可能挂其它器件）。
     * PID 不匹配时反初始化并返回 NOT_FOUND，避免把错误图像当成正常帧使用。
     */
    sensor_t *sensor = esp_camera_sensor_get();
    if (sensor == NULL || sensor->id.PID != OV3660_PID)
    {
        uint16_t product_id = sensor == NULL ? 0 : sensor->id.PID;
        ESP_LOGE(TAG, "Unexpected camera sensor PID: 0x%04x", product_id);
        (void)esp_camera_deinit();
        (void)pca9557_board_set(PCA9557_CAMERA_PWDN, true);
        return DESK_COMPANION_STATUS_NOT_FOUND;
    }

#if CONFIG_DESK_COMPANION_CAMERA_FAST_RGB565
    /* 240x320 与 QVGA 像素数相同，保持原 SYSCLK:PCLK=2:1 时序。
     * 快速档位用 pre=/2 将 PLL 参考输入降到 10 MHz；中间档位使用 seld5=/2，
     * 40 使用 seld5=/1，VCO 分别为 200/240/280/290/300/160 MHz。
     * 此调用必须在最终 framesize 设置之后，因为 set_framesize 会重置 PLL。 */
    if (!monitor_mode && !s_force_default_clock)
    {
#if CONFIG_DESK_COMPANION_CAMERA_CLOCK_25
        const int multiplier = 20;
        const int pre_div = 2;
        const int seld5 = 2;
        const unsigned sysclk_hz = 25000000;
#elif CONFIG_DESK_COMPANION_CAMERA_CLOCK_30
        const int multiplier = 24;
        const int pre_div = 2;
        const int seld5 = 2;
        const unsigned sysclk_hz = 30000000;
#elif CONFIG_DESK_COMPANION_CAMERA_CLOCK_35
        const int multiplier = 28;
        const int pre_div = 2;
        const int seld5 = 2;
        const unsigned sysclk_hz = 35000000;
#elif CONFIG_DESK_COMPANION_CAMERA_CLOCK_36_25
        const int multiplier = 29;
        const int pre_div = 2;
        const int seld5 = 2;
        const unsigned sysclk_hz = 36250000;
#elif CONFIG_DESK_COMPANION_CAMERA_CLOCK_37_5
        const int multiplier = 30;
        const int pre_div = 2;
        const int seld5 = 2;
        const unsigned sysclk_hz = 37500000;
#else
        /* 倍频字段最多 31，改用 seld5=/1；root_2x=1 的实测不符合驱动时钟计算。 */
        const int multiplier = 16;
        const int pre_div = 2;
        const int seld5 = 0;
        const unsigned sysclk_hz = 40000000;
#endif
#if CONFIG_DESK_COMPANION_CAMERA_PCLK_16
        const int pclk_div = 5;
        const unsigned pclk_hz = 16000000;
#else
        const int pclk_div = 4;
        const unsigned pclk_hz = sysclk_hz / 2;
#endif
        if (sensor->set_pll(sensor, 0, multiplier, 1, 0, pre_div, seld5, 1, pclk_div) != 0)
        {
            ESP_LOGE(TAG, "OV3660 preview PLL setup failed");
            (void)esp_camera_deinit();
            (void)pca9557_board_set(PCA9557_CAMERA_PWDN, true);
            return DESK_COMPANION_STATUS_IO;
        }
        s_fast_clock_active = true;
        s_sysclk_hz = sysclk_hz;
        s_pclk_hz = pclk_hz;
    }
#endif

    /* 明确恢复正常彩色处理与自动曝光/白平衡，不使用固定光源补偿。 */
    if (sensor->set_special_effect(sensor, 0) != 0 ||
        sensor->set_whitebal(sensor, 1) != 0 ||
        sensor->set_wb_mode(sensor, 0) != 0 ||
        sensor->set_saturation(sensor, 0) != 0 ||
        sensor->set_exposure_ctrl(sensor, 1) != 0 ||
        sensor->set_gain_ctrl(sensor, 1) != 0 ||
        /* FPC3 模组的实际安装方向需要上下翻转。 */
        sensor->set_vflip(sensor, 1) != 0 ||
        camera_configure_banding(sensor) != 0)
    {
        ESP_LOGE(TAG, "OV3660 image setup failed");
        (void)esp_camera_deinit();
        (void)pca9557_board_set(PCA9557_CAMERA_PWDN, true);
        return DESK_COMPANION_STATUS_IO;
    }

    /* 元数据和传感器输出都必须是真实的 240x320，不能只改 App 的解释方式。 */
    int output_width = sensor->get_reg == NULL ? -1 : sensor->get_reg(sensor, 0x3808, 0xffff);
    int output_height = sensor->get_reg == NULL ? -1 : sensor->get_reg(sensor, 0x380a, 0xffff);
    if (sensor->status.framesize != (monitor_mode ? FRAMESIZE_QVGA : FRAMESIZE_240X320) ||
        output_width != (monitor_mode ? 320 : CAMERA_CAPTURE_WIDTH) ||
        output_height != (monitor_mode ? 240 : CAMERA_CAPTURE_HEIGHT))
    {
        ESP_LOGE(TAG, "OV3660 portrait output mismatch: framesize=%d, DVP=%dx%d",
                 sensor->status.framesize, output_width, output_height);
        (void)esp_camera_deinit();
        (void)pca9557_board_set(PCA9557_CAMERA_PWDN, true);
        return DESK_COMPANION_STATUS_IO;
    }

    s_initialized = true;
    if (monitor_mode)
    {
        /* OV3660 驱动在 20 MHz XCLK、QVGA JPEG 下选择 50/10 MHz。
         * 独立诊断另读回 PLL 寄存器，配置日志不能冒充硬件测量。 */
        s_sysclk_hz = 50000000;
        s_pclk_hz = 10000000;
    }
    ESP_LOGI(TAG, "OV3660 initialization completed in %u ms",
             (unsigned)(xTaskGetTickCount() - started) * portTICK_PERIOD_MS);
    ESP_LOGI(TAG, "OV3660 detected: PID=0x%04x, %s, XCLK=%d MHz",
             sensor->id.PID, monitor_mode ? "JPEG QVGA, 3 FB/latest" : "RGB565 240x320, 3 FB/latest",
             CAMERA_XCLK_FREQUENCY_HZ / 1000000);
    ESP_LOGI(TAG, "Preview clocks (configured): SYSCLK=%u kHz, PCLK=%u kHz (%s)",
             s_sysclk_hz / 1000, s_pclk_hz / 1000,
             s_fast_clock_active ? "fast RGB565" : "driver default");
    return DESK_COMPANION_STATUS_OK;
}

desk_companion_status_t ov3660_init(void)
{
    return camera_init(false);
}

desk_companion_status_t ov3660_init_monitor(void)
{
    return camera_init(true);
}

/**
 * @brief 取一帧图像。成功返回的 data 指向 DMA 缓冲，用完必须 release。
 */
desk_companion_status_t ov3660_capture(ov3660_frame_t *frame)
{
    if (!s_initialized)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    if (frame == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }

    /* 等待一个完整帧；另一缓冲继续采集，取帧后仍须显式归还。 */
    camera_fb_t *frame_buffer = esp_camera_fb_get();
    if (frame_buffer == NULL && s_fast_clock_active)
    {
        /* 快速档位取帧超时时重建驱动和传感器，当前预览退回默认时序。
         * 只改 PLL 不重建可能留下停止的 DMA 状态；此时没有借出的帧。 */
        ESP_LOGW(TAG, "Fast RGB565 capture timed out; restarting with default clocks");
        if (esp_camera_deinit() != ESP_OK)
        {
            return DESK_COMPANION_STATUS_IO;
        }
        s_initialized = false;
        s_force_default_clock = true;
        desk_companion_status_t status = ov3660_init();
        if (status != DESK_COMPANION_STATUS_OK)
        {
            return status;
        }
        frame_buffer = esp_camera_fb_get();
    }
    if (frame_buffer == NULL)
    {
        ESP_LOGE(TAG, "Frame capture failed");
        return DESK_COMPANION_STATUS_TIMEOUT;
    }

    /* 原厂句柄保存在 private_handle 中，仅用于归还，不对上层暴露类型。 */
    frame->data = frame_buffer->buf;
    frame->length = frame_buffer->len;
    frame->width = (uint16_t)frame_buffer->width;
    frame->height = (uint16_t)frame_buffer->height;
    frame->private_handle = frame_buffer;
    return DESK_COMPANION_STATUS_OK;
}

/**
 * @brief 归还帧缓冲区并清空描述结构；重复调用安全。
 */
void ov3660_release_frame(ov3660_frame_t *frame)
{
    if (frame == NULL || frame->private_handle == NULL)
    {
        return;
    }

    esp_camera_fb_return((camera_fb_t *)frame->private_handle);
    frame->data = NULL;
    frame->length = 0;
    frame->width = 0;
    frame->height = 0;
    frame->private_handle = NULL;
}

static void camera_log_registers(void)
{
    sensor_t *sensor = esp_camera_sensor_get();
    if (sensor == NULL || sensor->get_reg == NULL)
    {
        ESP_LOGW(TAG, "Sensor register readback unavailable");
        return;
    }
    /* 读回硬件输出尺寸与内部读出窗口，不能只依据软件 framesize 字段判断。 */
    const uint16_t addresses[] = {
        0x3800, 0x3802, 0x3804, 0x3806, 0x3808, 0x380a,
        0x380c, 0x380e, 0x3810, 0x3812,
        0x3a08, 0x3a0a, 0x3a02, 0x3a14,
    };
    int values[sizeof(addresses) / sizeof(addresses[0])];
    for (unsigned index = 0; index < sizeof(addresses) / sizeof(addresses[0]); ++index)
    {
        values[index] = sensor->get_reg(sensor, addresses[index], 0xffff);
        if (values[index] < 0)
        {
            ESP_LOGW(TAG, "Sensor register 0x%04x read failed", addresses[index]);
            return;
        }
    }
    int isp = sensor->get_reg(sensor, 0x5001, 0xff);
    int vertical = sensor->get_reg(sensor, 0x3820, 0xff);
    int horizontal = sensor->get_reg(sensor, 0x3821, 0xff);
    ESP_LOGI(TAG, "Sensor readback: status.framesize=%d (portrait=%d), pixformat=%d; DVP output=%dx%d",
             sensor->status.framesize, FRAMESIZE_240X320, sensor->pixformat, values[4], values[5]);
    ESP_LOGI(TAG, "Sensor window: start=%d,%d end=%d,%d offset=%d,%d; HTS=%d VTS=%d",
             values[0], values[1], values[2], values[3], values[8], values[9], values[6], values[7]);
    ESP_LOGI(TAG, "Sensor ISP: 0x5001=0x%x 0x3820=0x%x 0x3821=0x%x; scale=%d binning_v=%d binning_h=%d",
             isp, vertical, horizontal, isp < 0 ? -1 : !!(isp & 0x20),
             vertical < 0 ? -1 : !!(vertical & 1), horizontal < 0 ? -1 : !!(horizontal & 1));
    const uint16_t clock_addresses[] = {0x303a, 0x303b, 0x303c, 0x303d, 0x3824, 0x460c};
    int clocks[6];
    for (unsigned index = 0; index < 6; ++index)
    {
        clocks[index] = sensor->get_reg(sensor, clock_addresses[index], 0xff);
        if (clocks[index] < 0)
        {
            ESP_LOGW(TAG, "PLL register 0x%04x read failed", clock_addresses[index]);
            return;
        }
    }
    ESP_LOGI(TAG, "Sensor PLL readback: 303a=%02x 303b=%02x 303c=%02x 303d=%02x 3824=%02x 460c=%02x; PSRAM_DMA=%d",
             clocks[0], clocks[1], clocks[2], clocks[3], clocks[4], clocks[5], esp_camera_get_psram_mode());
    int aec = sensor->get_reg(sensor, 0x3a00, 0xff);
    int manual = sensor->get_reg(sensor, 0x3503, 0xff);
    int exposure = sensor->get_reg(sensor, 0x3500, 0xffffff);
    ESP_LOGI(TAG, "Sensor AEC readback: ctrl=%02x manual=%02x exposure=%d/16 lines; band50=%d band60=%d max60=%d max50=%d",
             aec, manual, exposure, values[10], values[11], values[12], values[13]);
}

desk_companion_status_t ov3660_measure_capture(uint32_t duration_ms, bool (*keep_running)(void))
{
    if (!s_initialized)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    if (duration_ms < 1000 || duration_ms > 60000)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    camera_log_registers();
    sensor_t *sensor = esp_camera_sensor_get();
    bool jpeg_mode = sensor != NULL && sensor->pixformat == PIXFORMAT_JPEG;
    ESP_LOGI(TAG, "Capture-only diagnostic: warmup=2000 ms sample=%u ms; no conversion/display",
             (unsigned)duration_ms);
    int64_t warmup_end_us = esp_timer_get_time() + 2000000;
    int64_t first_received_us = 0;
    int64_t last_received_us = 0;
    int64_t next_report_us = 0;
    uint64_t first_capture_us = 0;
    uint64_t last_capture_us = 0;
    uint64_t minimum_interval_us = UINT64_MAX;
    uint64_t maximum_interval_us = 0;
    uint64_t wait_time_us = 0;
    unsigned frames = 0;
    unsigned failures = 0;
    unsigned invalid_frames = 0;
    unsigned timestamp_errors = 0;
    uint64_t payload_bytes = 0;
    unsigned multipart_frames = 0;
    for (;;)
    {
        if (keep_running != NULL && !keep_running())
        {
            ESP_LOGI(TAG, "Capture-only diagnostic cancelled");
            return DESK_COMPANION_STATUS_INVALID_STATE;
        }
        int64_t wait_started_us = esp_timer_get_time();
        ov3660_frame_t frame = {0};
        desk_companion_status_t status = ov3660_capture(&frame);
        int64_t received_us = esp_timer_get_time();
        if (status != DESK_COMPANION_STATUS_OK)
        {
            if (++failures >= 3)
            {
                return status;
            }
            continue;
        }
        camera_fb_t *driver_frame = (camera_fb_t *)frame.private_handle;
        uint64_t captured_us = (uint64_t)driver_frame->timestamp.tv_sec * 1000000 +
                               (uint64_t)driver_frame->timestamp.tv_usec;
        bool valid = jpeg_mode
                         ? frame.width == 320 && frame.height == 240 && frame.length >= 4 &&
                               frame.data[0] == 0xff && frame.data[1] == 0xd8 &&
                               frame.data[frame.length - 2] == 0xff && frame.data[frame.length - 1] == 0xd9
                         : frame.width == CAMERA_CAPTURE_WIDTH && frame.height == CAMERA_CAPTURE_HEIGHT &&
                               frame.length == CAMERA_CAPTURE_BYTES;
        size_t payload_length = frame.length;
        /* 保留时间戳后立即归还；没有像素读取、缩放或 LVGL 调用。 */
        ov3660_release_frame(&frame);
        if (received_us < warmup_end_us)
        {
            continue;
        }
        if (frames == 0)
        {
            first_received_us = received_us;
            first_capture_us = captured_us;
            next_report_us = received_us + 5000000;
        }
        else if (captured_us > last_capture_us)
        {
            uint64_t interval_us = captured_us - last_capture_us;
            if (interval_us < minimum_interval_us)
            {
                minimum_interval_us = interval_us;
            }
            if (interval_us > maximum_interval_us)
            {
                maximum_interval_us = interval_us;
            }
        }
        else
        {
            ++timestamp_errors;
        }
        ++frames;
        payload_bytes += payload_length;
        multipart_frames += payload_length > 4000;
        invalid_frames += !valid;
        wait_time_us += (uint64_t)(received_us - wait_started_us);
        last_capture_us = captured_us;
        last_received_us = received_us;
        if (received_us >= next_report_us)
        {
            unsigned fps_tenths = (unsigned)((uint64_t)(frames - 1) * 10000000 /
                                            (received_us - first_received_us));
            ESP_LOGI(TAG, "Capture-only progress: %u frames, %u.%u fps, invalid=%u failures=%u",
                     frames, fps_tenths / 10, fps_tenths % 10, invalid_frames, failures);
            next_report_us = received_us + 5000000;
        }
        if (received_us - first_received_us >= (int64_t)duration_ms * 1000)
        {
            break;
        }
    }
    unsigned wall_fps_tenths = (unsigned)((uint64_t)(frames - 1) * 10000000 /
                                         (last_received_us - first_received_us));
    unsigned timestamp_fps_tenths = last_capture_us > first_capture_us
                                       ? (unsigned)((uint64_t)(frames - 1) * 10000000 /
                                                    (last_capture_us - first_capture_us))
                                       : 0;
    ESP_LOGI(TAG, "Capture-only result: frames=%u elapsed=%u ms wall=%u.%u fps timestamp=%u.%u fps avg_get=%u ms",
             frames, (unsigned)((last_received_us - first_received_us) / 1000),
             wall_fps_tenths / 10, wall_fps_tenths % 10, timestamp_fps_tenths / 10, timestamp_fps_tenths % 10,
             (unsigned)(wait_time_us / frames / 1000));
    ESP_LOGI(TAG, "Capture-only payload: %u bytes/frame, multipart=%u, invalid=%u",
             (unsigned)(payload_bytes / frames), multipart_frames, invalid_frames);
    ESP_LOGI(TAG, "Capture-only integrity: %s expected=%u bytes (JPEG variable); invalid=%u failures=%u timestamp_errors=%u interval=%u..%u us",
             jpeg_mode ? "JPEG 320x240" : "RGB565 240x320", jpeg_mode ? 0 : (unsigned)CAMERA_CAPTURE_BYTES,
             invalid_frames, failures, timestamp_errors,
             minimum_interval_us == UINT64_MAX ? 0 : (unsigned)minimum_interval_us,
             (unsigned)maximum_interval_us);
    camera_log_registers();
    return DESK_COMPANION_STATUS_OK;
}

void ov3660_deinit(void)
{
    s_fast_clock_active = false;
    s_force_default_clock = false;
    if (!s_initialized)
    {
        return;
    }

    esp_err_t err = esp_camera_deinit();
    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "Camera deinit failed: %s", esp_err_to_name(err));
    }
    s_initialized = false;
    (void)pca9557_board_set(PCA9557_CAMERA_PWDN, true);
}
