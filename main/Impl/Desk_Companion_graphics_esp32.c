/* Impl 显示适配：原厂句柄仅在 Impl/private 内共享，不创建业务 UI。 */
#include "Desk_Companion_graphics_esp32.h"

#include <stdatomic.h>
#include <string.h>

#include "Desk_Companion_board_pins.h"
#include "Desk_Companion_cst816d.h"
#include "Desk_Companion_st7789p3.h"
#include "Desk_Companion_display_esp32.h"
#include "esp_lvgl_port.h"
#include "esp_lcd_touch.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "desk_graphics";

#ifndef DESK_SELF_TEST_SCREEN_CAPTURE
#define DESK_SELF_TEST_SCREEN_CAPTURE 0
#endif
static SemaphoreHandle_t s_flush_done;
static lv_display_t *s_display;
static atomic_uint s_completed_transfers;
static atomic_uint s_transfer_errors;
#if DESK_SELF_TEST_SCREEN_CAPTURE
static uint16_t *s_capture;
#endif

static bool graphics_set_camera_landscape(bool landscape)
{
    /* 状态页和相机页均为横屏；调用方持有 LVGL 锁。触摸仍按面板原生坐标校准。 */
    (void)landscape;
    if (s_display == NULL)
    {
        return false;
    }
    if (lv_display_get_rotation(s_display) == LV_DISPLAY_ROTATION_270)
    {
        return true;
    }
    lv_display_set_rotation(s_display, LV_DISPLAY_ROTATION_270);
    ESP_LOGI(TAG, "LCD display: 320x240 counterclockwise landscape");
    return true;
}

#if CONFIG_DESK_COMPANION_LCD_DIAGNOSTIC
/* 单显示、至多一笔颜色传输；ISR 与任务共享统计时用短临界区保护。 */
static portMUX_TYPE s_stats_lock = portMUX_INITIALIZER_UNLOCKED;
static struct
{
    uint32_t chunks;
    uint32_t pixels;
    uint32_t full_refreshes;
    uint32_t transfer_us;
    uint32_t handler_us;
    uint32_t handlers;
    uint32_t errors;
    uint32_t pending_started_us;
    uint32_t pending_pixels;
    uint32_t refresh_pixels;
    uint32_t refresh_started_us;
    uint32_t pending_refresh_started_us;
    uint32_t completed_us;
    uint32_t previous_full_us;
    uint32_t interval_us;
    uint32_t intervals;
    uint32_t interval_min_us;
    uint32_t interval_max_us;
    uint32_t full_latency_us;
    uint32_t stage_started_us;
    uint32_t stage_wait_us;
    uint32_t stage_us;
    uint32_t stages;
    uint32_t wait_us;
    uint32_t gap_us;
    uint32_t gaps;
    bool pending_last;
    bool pending_full;
} s_stats;
static uint32_t s_stats_started_us;
#endif

static bool IRAM_ATTR graphics_color_done(esp_lcd_panel_io_handle_t io,
                                          esp_lcd_panel_io_event_data_t *event, void *context)
{
    (void)io;
    (void)event;
    (void)context;
    atomic_fetch_add(&s_completed_transfers, 1);
#if CONFIG_DESK_COMPANION_LCD_DIAGNOSTIC
    uint32_t now_us = (uint32_t)esp_timer_get_time();
    portENTER_CRITICAL_ISR(&s_stats_lock);
    ++s_stats.chunks;
    s_stats.pixels += s_stats.pending_pixels;
    s_stats.transfer_us += now_us - s_stats.pending_started_us;
    s_stats.completed_us = now_us;
    if (s_stats.pending_full)
    {
        ++s_stats.full_refreshes;
        s_stats.full_latency_us += now_us - s_stats.pending_refresh_started_us;
        if (s_stats.previous_full_us != 0)
        {
            uint32_t interval = now_us - s_stats.previous_full_us;
            s_stats.interval_us += interval;
            ++s_stats.intervals;
            if (s_stats.interval_min_us == 0 || interval < s_stats.interval_min_us)
            {
                s_stats.interval_min_us = interval;
            }
            if (interval > s_stats.interval_max_us)
            {
                s_stats.interval_max_us = interval;
            }
        }
        s_stats.previous_full_us = now_us;
    }
    else if (s_stats.pending_last)
    {
        /* 局部刷新中断整屏序列，不把下一次打开的间隔当作预览抖动。 */
        s_stats.previous_full_us = 0;
    }
    portEXIT_CRITICAL_ISR(&s_stats_lock);
#endif
    /* 不在 ISR 调用 flush_ready。每次提交只产生一个完成信号，由 wait_cb 消费，
     * LVGL 随后自行释放缓冲；即使 DMA 先于 wait_cb 完成，也不会丢失唤醒。 */
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_flush_done, &woken);
    return woken == pdTRUE;
}

static void graphics_flush_wait(lv_display_t *display)
{
    (void)display;
#if CONFIG_DESK_COMPANION_LCD_DIAGNOSTIC
    uint32_t started_us = (uint32_t)esp_timer_get_time();
#endif
    /* 保持图形锁，释放 CPU；DMA 真正完成前不可把绘制缓冲归还 LVGL。 */
    xSemaphoreTake(s_flush_done, portMAX_DELAY);
#if CONFIG_DESK_COMPANION_LCD_DIAGNOSTIC
    uint32_t elapsed_us = (uint32_t)esp_timer_get_time() - started_us;
    portENTER_CRITICAL(&s_stats_lock);
    s_stats.wait_us += elapsed_us;
    s_stats.stage_wait_us += elapsed_us;
    portEXIT_CRITICAL(&s_stats_lock);
#endif
}

static void graphics_flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void)display;
#if DESK_SELF_TEST_SCREEN_CAPTURE
    if (s_capture != NULL && area->x1 >= 0 && area->y1 >= 0 && area->x2 < 320 && area->y2 < 240)
    {
        size_t width = lv_area_get_width(area);
        for (int row = area->y1; row <= area->y2; ++row)
        {
            memcpy(s_capture + row * 320 + area->x1,
                   pixels + (row - area->y1) * width * 2, width * 2);
        }
    }
#endif
#if CONFIG_DESK_COMPANION_LCD_DIAGNOSTIC
    portENTER_CRITICAL(&s_stats_lock);
    s_stats.pending_started_us = (uint32_t)esp_timer_get_time();
    s_stats.pending_pixels = (uint32_t)lv_area_get_size(area);
    s_stats.stage_us += s_stats.pending_started_us - s_stats.stage_started_us - s_stats.stage_wait_us;
    ++s_stats.stages;
    s_stats.refresh_pixels += s_stats.pending_pixels;
    if (s_stats.refresh_pixels > s_stats.pending_pixels)
    {
        s_stats.gap_us += s_stats.pending_started_us - s_stats.completed_us;
        ++s_stats.gaps;
    }
    s_stats.pending_last = lv_display_flush_is_last(display);
    s_stats.pending_full = s_stats.pending_last &&
                           s_stats.refresh_pixels == BOARD_LCD_WIDTH * BOARD_LCD_HEIGHT;
    s_stats.pending_refresh_started_us = s_stats.refresh_started_us;
    portEXIT_CRITICAL(&s_stats_lock);
#endif
    /* 本板固定 RGB565 小端、无软件旋转，颜色配置与 ST7789P3 的 RAMCTRL 一致。
     * area 已包含 LVGL 显示偏移；面板接口的结束坐标是开区间。 */
    esp_err_t err = esp_lcd_panel_draw_bitmap(st7789p3_panel_handle(),
                                             area->x1, area->y1, area->x2 + 1, area->y2 + 1, pixels);
    if (err != ESP_OK)
    {
        atomic_fetch_add(&s_transfer_errors, 1);
        ESP_LOGE(TAG, "LCD flush failed: %s", esp_err_to_name(err));
#if CONFIG_DESK_COMPANION_LCD_DIAGNOSTIC
        portENTER_CRITICAL(&s_stats_lock);
        ++s_stats.errors;
        /* 有失败的周期不能计为成功完成整屏。 */
        s_stats.refresh_pixels = 0;
        portEXIT_CRITICAL(&s_stats_lock);
#endif
        /* 一个绘制块小于 SPI 单次上限：失败时没有已提交的分块 DMA，解除等待。 */
        xSemaphoreGive(s_flush_done);
    }
#if CONFIG_DESK_COMPANION_LCD_DIAGNOSTIC
    portENTER_CRITICAL(&s_stats_lock);
    s_stats.stage_started_us = (uint32_t)esp_timer_get_time();
    s_stats.stage_wait_us = 0;
    portEXIT_CRITICAL(&s_stats_lock);
#endif
}

#if CONFIG_DESK_COMPANION_LCD_DIAGNOSTIC
static void graphics_refresh_event(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    uint32_t now_us = (uint32_t)esp_timer_get_time();
    portENTER_CRITICAL(&s_stats_lock);
    if (code == LV_EVENT_REFR_START)
    {
        s_stats.refresh_pixels = 0;
        s_stats.refresh_started_us = now_us;
        s_stats.stage_started_us = now_us;
        s_stats.stage_wait_us = 0;
    }
    else if (s_stats.refresh_pixels > 0)
    {
        s_stats.handler_us += now_us - s_stats.refresh_started_us;
        ++s_stats.handlers;
    }
    portEXIT_CRITICAL(&s_stats_lock);
}

static void graphics_stats_log(lv_timer_t *timer)
{
    (void)timer;
    uint32_t now_us = (uint32_t)esp_timer_get_time();
    uint32_t elapsed_us = now_us - s_stats_started_us;
    s_stats_started_us = now_us;
    portENTER_CRITICAL(&s_stats_lock);
    uint32_t chunks = s_stats.chunks;
    uint32_t pixels = s_stats.pixels;
    uint32_t full = s_stats.full_refreshes;
    uint32_t transfer_us = s_stats.transfer_us;
    uint32_t handler_us = s_stats.handler_us;
    uint32_t handlers = s_stats.handlers;
    uint32_t errors = s_stats.errors;
    uint32_t stage_us = s_stats.stage_us;
    uint32_t stages = s_stats.stages;
    uint32_t wait_us = s_stats.wait_us;
    uint32_t gap_us = s_stats.gap_us;
    uint32_t gaps = s_stats.gaps;
    uint32_t full_latency_us = s_stats.full_latency_us;
    uint32_t interval_us = s_stats.interval_us;
    uint32_t intervals = s_stats.intervals;
    uint32_t interval_min_us = s_stats.interval_min_us;
    uint32_t interval_max_us = s_stats.interval_max_us;
    s_stats.chunks = s_stats.pixels = s_stats.full_refreshes = 0;
    s_stats.transfer_us = s_stats.handler_us = s_stats.handlers = s_stats.errors = 0;
    s_stats.stage_us = s_stats.stages = s_stats.wait_us = s_stats.gap_us = s_stats.gaps = 0;
    s_stats.full_latency_us = s_stats.interval_us = s_stats.intervals = 0;
    s_stats.interval_min_us = s_stats.interval_max_us = 0;
    portEXIT_CRITICAL(&s_stats_lock);
    if (chunks > 0 && elapsed_us > 0)
    {
        unsigned fps_tenths = (unsigned)((uint64_t)full * 10000000 / elapsed_us);
        ESP_LOGI(TAG, "LCD completed: full=%u (%u.%u fps) chunks=%u pixels=%u; avg handler=%u us transfer=%u us/chunk errors=%u; window=%u us",
                 (unsigned)full, fps_tenths / 10, fps_tenths % 10, (unsigned)chunks, (unsigned)pixels,
                 handlers ? (unsigned)(handler_us / handlers) : 0,
                 (unsigned)(transfer_us / chunks), (unsigned)errors, (unsigned)elapsed_us);
        /* stage 是两次提交之间扣除 DMA 等待的墙钟时间，含调度与 LVGL 绘制；
         * transfer 从 draw_bitmap 调用前到 ISR，包含命令/排队；gap 仅统计屏内块间空隙。
         * 三者存在重叠，不能相加当作 CPU 计算时间。 */
        ESP_LOGI(TAG, "LCD stages: work=%u us/chunk wait=%u us/chunk gap=%u us/gap full=%u us; interval n=%u avg=%u min=%u max=%u us",
                 stages ? (unsigned)(stage_us / stages) : 0,
                 stages ? (unsigned)(wait_us / stages) : 0,
                 gaps ? (unsigned)(gap_us / gaps) : 0,
                 full ? (unsigned)(full_latency_us / full) : 0,
                 (unsigned)intervals, intervals ? (unsigned)(interval_us / intervals) : 0,
                 (unsigned)interval_min_us, (unsigned)interval_max_us);
        lv_mem_monitor_t memory;
        lv_mem_monitor(&memory);
        ESP_LOGI(TAG, "LVGL heap: used=%u peak=%u free=%u largest=%u; internal free=%u DMA largest=%u",
                 (unsigned)(memory.total_size - memory.free_size), (unsigned)memory.max_used,
                 (unsigned)memory.free_size, (unsigned)memory.free_biggest_size,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
    }
}
#endif

/* 原厂显示绑定集中在 Impl 内部。 */

/**
 * @brief 依次创建 LVGL 端口、显示设备与触摸输入设备，并导出加锁函数。
 *
 * @param port 输出图形端口，不暴露任何原厂句柄。
 */
desk_companion_status_t graphics_esp32_init(graphics_port_t *port)
{
    if (port == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    /* 先清零：任一步失败时调用方看到的仍是"未初始化"的端口。 */
    *port = (graphics_port_t){0};
    desk_companion_status_t status = st7789p3_init();
    if (status != DESK_COMPANION_STATUS_OK)
    {
        return status;
    }
    /* LVGL 端口自身运行一个刷新任务，所有 lv_* 调用需经其锁串行化。 */
    lvgl_port_cfg_t config = ESP_LVGL_PORT_INIT_CONFIG();
    if (lvgl_port_init(&config) != ESP_OK)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    s_flush_done = xSemaphoreCreateBinary();
    if (s_flush_done == NULL)
    {
        lvgl_port_deinit();
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    lvgl_port_display_cfg_t display_config = {
        .io_handle = st7789p3_io_handle(),
        .panel_handle = st7789p3_panel_handle(),
        /* 恢复已验证的 32 行双缓冲，共占 30720 字节内部 DMA。
         * LVGL 对象池由 48 KB 缩到 32 KB，抵消新增 DMA 并为 TLS/AES 留出余量。
         * LVGL 9 端口未实现 trans_size 分块，不能只把画布移到 PSRAM 假定零 DMA 开销。 */
        .buffer_size = BOARD_LCD_WIDTH * 32,
        .double_buffer = true,
        .hres = BOARD_LCD_WIDTH,
        .vres = BOARD_LCD_HEIGHT,
        /* 必须与 st7789p3_init() 中的 RGB565 + 小端配置一致，否则颜色会错位。 */
        .color_format = LV_COLOR_FORMAT_RGB565,
        /* buff_dma=true 让 esp_lvgl_port 自行把缓冲分配到可 DMA 的内部内存。 */
        .flags = {.buff_dma = true, .swap_bytes = false},
    };
    /* 创建和替换回调期间持锁，防止刷新任务先发起传输再更换完成通知。 */
    lvgl_port_lock(0);
    lv_display_t *display = lvgl_port_add_disp(&display_config);
    if (display == NULL)
    {
        lvgl_port_unlock();
        vSemaphoreDelete(s_flush_done);
        s_flush_done = NULL;
        lvgl_port_deinit();
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    const esp_lcd_panel_io_callbacks_t callbacks = {.on_color_trans_done = graphics_color_done};
    if (esp_lcd_panel_io_register_event_callbacks(st7789p3_io_handle(), &callbacks, NULL) != ESP_OK)
    {
        lvgl_port_remove_disp(display);
        lvgl_port_unlock();
        vSemaphoreDelete(s_flush_done);
        s_flush_done = NULL;
        lvgl_port_deinit();
        return DESK_COMPANION_STATUS_IO;
    }
    lv_display_set_flush_cb(display, graphics_flush);
    lv_display_set_flush_wait_cb(display, graphics_flush_wait);
    /* 面板原生 240x320，逆时针旋转后界面坐标为 320x240；端口同步设置面板扫描方向。 */
    lv_display_set_rotation(display, LV_DISPLAY_ROTATION_270);
#if CONFIG_DESK_COMPANION_LCD_DIAGNOSTIC
    lv_display_add_event_cb(display, graphics_refresh_event, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(display, graphics_refresh_event, LV_EVENT_REFR_READY, NULL);
    s_stats_started_us = (uint32_t)esp_timer_get_time();
    if (lv_timer_create(graphics_stats_log, 2000, NULL) == NULL)
    {
        ESP_LOGW(TAG, "LCD diagnostic timer unavailable");
    }
#endif
    lvgl_port_unlock();
    ESP_LOGI(TAG, "LCD DMA completion uses blocking wait; RGB565, 32-line double buffer");
    ESP_LOGI(TAG, "LCD draw buffers: 2 x %u bytes; internal free=%u, DMA free=%u, DMA largest=%u",
             (unsigned)(display_config.buffer_size * 2),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
    /* 触摸故障时仍保留显示能力，让启动自检能显示具体失败原因。 */
    s_display = display;
    *port = (graphics_port_t){.lock = lvgl_port_lock, .unlock = lvgl_port_unlock,
                              .set_camera_landscape = graphics_set_camera_landscape};
    status = cst816d_init();
    if (status != DESK_COMPANION_STATUS_OK)
    {
        return status;
    }
    /* 触摸设备绑定到该显示；朝向修正参数已在 cst816d_init() 中按实测配置。 */
    lvgl_port_touch_cfg_t touch_config = {
        .disp = display,
        .handle = cst816d_handle(),
    };
    if (lvgl_port_add_touch(&touch_config) == NULL)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    return DESK_COMPANION_STATUS_OK;
}

desk_companion_status_t graphics_esp32_check_refresh(void)
{
    if (s_display == NULL)
    {
        return DESK_COMPANION_STATUS_NOT_FOUND;
    }
    for (unsigned attempt = 0; attempt < 100; ++attempt)
    {
        if (atomic_load(&s_transfer_errors) != 0)
        {
            return DESK_COMPANION_STATUS_IO;
        }
        if (atomic_load(&s_completed_transfers) != 0)
        {
            return DESK_COMPANION_STATUS_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return DESK_COMPANION_STATUS_TIMEOUT;
}

bool graphics_esp32_capture_start(void)
{
#if DESK_SELF_TEST_SCREEN_CAPTURE
    if (s_capture != NULL)
    {
        return false;
    }
    s_capture = heap_caps_malloc(320 * 240 * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_capture != NULL)
    {
        memset(s_capture, 0xff, 320 * 240 * 2);
    }
    return s_capture != NULL;
#else
    return false;
#endif
}

uint16_t *graphics_esp32_capture_finish(size_t *pixels)
{
    if (pixels == NULL)
    {
        return NULL;
    }
    *pixels = 0;
#if DESK_SELF_TEST_SCREEN_CAPTURE
    uint16_t *result = s_capture;
    s_capture = NULL;
    if (result != NULL)
    {
        *pixels = 320 * 240;
    }
    return result;
#else
    return NULL;
#endif
}
