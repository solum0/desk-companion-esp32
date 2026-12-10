/* App 相机预览：图形任务只提交请求，独立任务拥有摄像头与图像缓冲。 */
#include "desk_companion_camera_preview.h"
#include "private/desk_companion_camera_image.h"
#include "Desk_Companion_ov3660.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "lvgl.h"
/* LVGL 9.5 的总头文件不再导出图像缓存接口。 */
#include "src/misc/cache/instance/lv_image_cache.h"
#include "sdkconfig.h"
#include <stdatomic.h>
#include <stdlib.h>

#define CAMERA_CHANGED BIT0
#define CAMERA_STOPPED BIT1
#define CAMERA_AUDIO_STOPPED BIT2

static const char *TAG = "desk_camera";
static graphics_port_t s_graphics;
static desk_camera_event_callback_t s_event_callback;
static EventGroupHandle_t s_events;
static TaskHandle_t s_task;
static atomic_bool s_open_requested;
static atomic_bool s_stop_requested;
static atomic_bool s_retry_requested;
static atomic_bool s_lifecycle_active;
static atomic_uint s_opened_tick;
/* 以下对象只在图形锁内访问；图像缓冲直到预览页面删除后才可释放。 */
static lv_obj_t *s_panel;
static lv_obj_t *s_previous_screen;
static lv_obj_t *s_image;
static lv_obj_t *s_fps_label;
static lv_obj_t *s_status_label;
static lv_obj_t *s_retry_button;
static lv_image_dsc_t s_image_descriptor;

static void camera_restore_screen(void)
{
    /* 调用方持图形锁；后台状态页一直保留，只在预览仍占用显示时切回。 */
    if (s_panel != NULL && lv_screen_active() == s_panel && s_previous_screen != NULL)
    {
        lv_screen_load(s_previous_screen);
    }
    if (s_panel != NULL && !s_graphics.set_camera_landscape(false))
    {
        ESP_LOGE(TAG, "Failed to restore landscape display");
    }
}

void desk_camera_preview_close(void)
{
    if (atomic_exchange(&s_open_requested, false))
    {
        ESP_LOGI(TAG, "Preview close requested");
    }
    if (s_panel != NULL)
    {
        /* 立即隐藏，返回按钮不等待阻塞取帧结束。 */
        camera_restore_screen();
        lv_obj_add_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_events != NULL)
    {
        xEventGroupSetBits(s_events, CAMERA_CHANGED);
    }
}

static void camera_close_clicked(lv_event_t *event)
{
    (void)event;
    ESP_LOGI(TAG, "Preview return clicked");
    desk_camera_preview_close();
}

void desk_camera_preview_audio_stopped(void)
{
    if (s_events != NULL)
    {
        xEventGroupSetBits(s_events, CAMERA_AUDIO_STOPPED | CAMERA_CHANGED);
    }
}

static void camera_retry_clicked(lv_event_t *event)
{
    (void)event;
    ESP_LOGI(TAG, "Preview retry requested");
    lv_label_set_text(s_fps_label, "0.0FPS");
    atomic_store(&s_retry_requested, true);
    xEventGroupSetBits(s_events, CAMERA_CHANGED);
}

void desk_camera_preview_open(void)
{
    if (atomic_load(&s_stop_requested) || s_events == NULL)
    {
        return;
    }
    if (!s_graphics.set_camera_landscape(true))
    {
        ESP_LOGE(TAG, "Failed to enter landscape display");
        return;
    }
    if (s_panel == NULL)
    {
        /* 独立活动页使 LVGL 遮挡判断跳过画面下面的背景和状态控件。
         * 后台联网/会话仍更新原状态页，返回时直接恢复最新内容。 */
        s_previous_screen = lv_screen_active();
        s_panel = lv_obj_create(NULL);
        lv_obj_set_size(s_panel, DESK_CAMERA_IMAGE_WIDTH, DESK_CAMERA_IMAGE_HEIGHT);
        lv_obj_center(s_panel);
        lv_obj_remove_flag(s_panel, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_pad_all(s_panel, 0, 0);
        lv_obj_set_style_border_width(s_panel, 0, 0);
        lv_obj_set_style_radius(s_panel, 0, 0);
        lv_obj_set_style_bg_color(s_panel, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(s_panel, LV_OPA_COVER, 0);
        lv_obj_set_style_text_color(s_panel, lv_color_white(), 0);

        /* 图像先创建，悬浮控件随后创建，保证控件始终叠在全屏画面上。 */
        s_image = lv_image_create(s_panel);
        lv_obj_set_size(s_image, DESK_CAMERA_IMAGE_WIDTH, DESK_CAMERA_IMAGE_HEIGHT);
        lv_obj_align(s_image, LV_ALIGN_TOP_LEFT, 0, 0);

        s_fps_label = lv_label_create(s_panel);
        lv_label_set_text(s_fps_label, "0.0FPS");
        lv_obj_set_style_bg_color(s_fps_label, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(s_fps_label, LV_OPA_50, 0);
        lv_obj_set_style_text_color(s_fps_label, lv_color_white(), 0);
        lv_obj_set_style_pad_all(s_fps_label, 4, 0);
        lv_obj_set_style_radius(s_fps_label, 4, 0);
        lv_obj_align(s_fps_label, LV_ALIGN_TOP_LEFT, 8, 8);

        lv_obj_t *close = lv_button_create(s_panel);
        lv_obj_set_size(close, 44, 44);
        lv_obj_align(close, LV_ALIGN_TOP_RIGHT, -8, 8);
        lv_obj_set_style_radius(close, 22, 0);
        lv_obj_set_style_bg_color(close, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(close, LV_OPA_50, 0);
        lv_obj_set_style_border_width(close, 0, 0);
        lv_obj_set_style_shadow_width(close, 0, 0);
        lv_obj_set_style_text_color(close, lv_color_white(), 0);
        lv_obj_add_event_cb(close, camera_close_clicked, LV_EVENT_CLICKED, NULL);
        lv_obj_t *label = lv_label_create(close);
        lv_label_set_text(label, LV_SYMBOL_RIGHT);
        lv_obj_center(label);

        s_retry_button = lv_button_create(s_panel);
        lv_obj_set_size(s_retry_button, 96, 40);
        lv_obj_align(s_retry_button, LV_ALIGN_CENTER, 0, 40);
        lv_obj_add_event_cb(s_retry_button, camera_retry_clicked, LV_EVENT_CLICKED, NULL);
        label = lv_label_create(s_retry_button);
        lv_label_set_text(label, LV_SYMBOL_REFRESH " Retry");
        lv_obj_center(label);
        lv_obj_add_flag(s_retry_button, LV_OBJ_FLAG_HIDDEN);

        s_status_label = lv_label_create(s_panel);
        lv_label_set_text(s_status_label, "Preparing camera...");
        lv_obj_set_style_text_align(s_status_label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(s_status_label);
    }
    lv_obj_remove_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
    if (lv_screen_active() != s_panel)
    {
        lv_screen_load(s_panel);
    }
    if (!atomic_exchange(&s_open_requested, true))
    {
        ESP_LOGI(TAG, "Preview open requested");
        atomic_store(&s_lifecycle_active, true);
        atomic_store(&s_opened_tick, xTaskGetTickCount());
        xEventGroupClearBits(s_events, CAMERA_AUDIO_STOPPED);
        s_event_callback(DESK_CAMERA_OPEN_REQUESTED);
    }
    xEventGroupSetBits(s_events, CAMERA_CHANGED);
}

static void camera_show_error(const char *message)
{
    if (s_graphics.lock(1000))
    {
        if (s_panel != NULL)
        {
            lv_label_set_text(s_fps_label, "0.0FPS");
            lv_label_set_text(s_status_label, message);
            lv_obj_remove_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(s_retry_button, LV_OBJ_FLAG_HIDDEN);
        }
        s_graphics.unlock();
    }
}

#if CONFIG_DESK_COMPANION_CAMERA_CAPTURE_DIAGNOSTIC
static bool camera_measure_keep_running(void)
{
    return atomic_load(&s_open_requested) && !atomic_load(&s_stop_requested);
}
#endif

static void camera_task(void *argument)
{
    (void)argument;
    uint8_t *pixels = NULL;
    bool initialized = false;
    bool failed = false;
    bool first_frame_pending = true;
    unsigned capture_failures = 0;
    unsigned frames = 0;
    uint64_t capture_time_us = 0;
    uint64_t convert_time_us = 0;
    uint64_t lock_time_us = 0;
    TickType_t fps_started = xTaskGetTickCount();
    for (;;)
    {
        bool stopping = atomic_load(&s_stop_requested);
        if (stopping || !atomic_load(&s_open_requested))
        {
            /* 删除源对象与缓存后才能释放像素；锁失败时保留资源并重试。 */
            if (!s_graphics.lock(1000))
            {
                continue;
            }
            if (!stopping && atomic_load(&s_open_requested))
            {
                s_graphics.unlock();
                continue;
            }
            if (s_panel != NULL)
            {
                camera_restore_screen();
                lv_obj_delete(s_panel);
            }
            s_panel = s_image = s_fps_label = s_status_label = s_retry_button = NULL;
            s_previous_screen = NULL;
            lv_image_cache_drop(&s_image_descriptor);
            s_graphics.unlock();
            if (initialized)
            {
                ov3660_deinit();
            }
            initialized = false;
            free(pixels);
            pixels = NULL;
            s_image_descriptor = (lv_image_dsc_t){0};
            failed = false;
            capture_failures = frames = 0;
            capture_time_us = convert_time_us = lock_time_us = 0;
            atomic_store(&s_retry_requested, false);
            if (stopping)
            {
                xEventGroupSetBits(s_events, CAMERA_STOPPED);
                vTaskSuspend(NULL);
            }
            /* 释放完成通知与打开回调在图形锁内串行，避免快速重进时误恢复音频。 */
            if (!s_graphics.lock(1000))
            {
                continue;
            }
            if (!atomic_load(&s_open_requested) && atomic_exchange(&s_lifecycle_active, false))
            {
                s_event_callback(DESK_CAMERA_CLOSED);
            }
            s_graphics.unlock();
            xEventGroupWaitBits(s_events, CAMERA_CHANGED, pdTRUE, pdFALSE, portMAX_DELAY);
            continue;
        }
        if (!(xEventGroupGetBits(s_events) & CAMERA_AUDIO_STOPPED))
        {
            /* 不轮询音频状态；停止完成、返回或重试事件均能立即唤醒。 */
            xEventGroupWaitBits(s_events, CAMERA_CHANGED, pdTRUE, pdFALSE, portMAX_DELAY);
            continue;
        }
        if (atomic_exchange(&s_retry_requested, false))
        {
            if (initialized)
            {
                ov3660_deinit();
            }
            initialized = false;
            failed = false;
            capture_failures = frames = 0;
            capture_time_us = convert_time_us = lock_time_us = 0;
        }
        if (!initialized && !failed)
        {
            if (pixels == NULL)
            {
                /* 工程 malloc 阈值为 0，普通像素缓冲优先放 PSRAM。 */
                pixels = calloc(2, DESK_CAMERA_IMAGE_BYTES);
            }
            desk_companion_status_t status = pixels == NULL ? DESK_COMPANION_STATUS_NO_MEMORY : ov3660_init();
            initialized = status == DESK_COMPANION_STATUS_OK;
            failed = !initialized;
            fps_started = xTaskGetTickCount();
            first_frame_pending = true;
#if CONFIG_DESK_COMPANION_CAMERA_CAPTURE_DIAGNOSTIC
            if (initialized && camera_measure_keep_running())
            {
                if (s_graphics.lock(1000))
                {
                    lv_label_set_text(s_status_label, "Measuring capture (32 s)...");
                    lv_obj_remove_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
                    s_graphics.unlock();
                }
                /* 诊断沿用唯一采集任务；结束后继续预览，返回操作可取消。 */
                desk_companion_status_t measured = ov3660_measure_capture(30000, camera_measure_keep_running);
                ESP_LOGI(TAG, "Capture diagnostic ended: status=%d; resuming preview", (int)measured);
                fps_started = xTaskGetTickCount();
            }
#endif
            if (failed)
            {
                ESP_LOGW(TAG, "Preview initialization failed: status=%d", (int)status);
                camera_show_error(pixels == NULL ? "Camera buffer unavailable" : "Camera unavailable");
            }
        }
        /* 初始化期间按了返回时直接清理，不再额外阻塞等待首帧。 */
        if (!atomic_load(&s_open_requested) || atomic_load(&s_stop_requested))
        {
            continue;
        }
        if (initialized && !failed)
        {
            /* 阻塞取帧始终在图形锁外，触摸和返回按钮继续响应。 */
            ov3660_frame_t frame = {0};
            int64_t capture_started_us = esp_timer_get_time();
            desk_companion_status_t status = ov3660_capture(&frame);
            int64_t captured_us = esp_timer_get_time();
            if (status == DESK_COMPANION_STATUS_OK)
            {
                capture_failures = 0;
                /* 只转换后台缓冲，耗时的像素处理不占图形锁；驱动帧及时归还。 */
                uint8_t *back_pixels = s_image_descriptor.data == pixels ? pixels + DESK_CAMERA_IMAGE_BYTES : pixels;
                bool valid = desk_camera_image_convert(frame.data, frame.length, frame.width, frame.height, back_pixels);
                ov3660_release_frame(&frame);
                int64_t converted_us = esp_timer_get_time();
                if (s_graphics.lock(1000))
                {
                    int64_t locked_us = esp_timer_get_time();
                    if (atomic_load(&s_open_requested) && !atomic_load(&s_stop_requested) && s_panel != NULL)
                    {
                        /* 换源在图形锁内完成，LVGL 只能读取完整的前台帧。 */
                        if (valid)
                        {
                            s_image_descriptor = (lv_image_dsc_t){
                                .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                                           .w = DESK_CAMERA_IMAGE_WIDTH, .h = DESK_CAMERA_IMAGE_HEIGHT,
                                           .stride = DESK_CAMERA_IMAGE_WIDTH * 2},
                                .data_size = DESK_CAMERA_IMAGE_BYTES, .data = back_pixels,
                            };
                            lv_image_cache_drop(&s_image_descriptor);
                            lv_image_set_src(s_image, &s_image_descriptor);
                            lv_obj_invalidate(s_image);
                            lv_obj_add_flag(s_retry_button, LV_OBJ_FLAG_HIDDEN);
                            lv_obj_add_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
                            if (first_frame_pending)
                            {
                                ESP_LOGI(TAG, "First preview frame submitted after %u ms",
                                         (unsigned)(xTaskGetTickCount() - atomic_load(&s_opened_tick)) * portTICK_PERIOD_MS);
                                first_frame_pending = false;
                            }
                            ++frames;
                            capture_time_us += (uint64_t)(captured_us - capture_started_us);
                            convert_time_us += (uint64_t)(converted_us - captured_us);
                            lock_time_us += (uint64_t)(locked_us - converted_us);
                            TickType_t elapsed = xTaskGetTickCount() - fps_started;
                            if (elapsed >= pdMS_TO_TICKS(1000))
                            {
                                unsigned fps_tenths = (unsigned)((uint64_t)frames * 10000 /
                                                               ((uint64_t)elapsed * portTICK_PERIOD_MS));
                                /* 复用每秒提交帧统计，避免逐帧更新文字增加重绘开销。 */
                                lv_label_set_text_fmt(s_fps_label, "%u.%uFPS", fps_tenths / 10, fps_tenths % 10);
                                /* 统计成功提交帧的平均分段耗时；lock 包括等待 LVGL 刷新结束。
                                 * fps 是提交速率，不代表 LCD 完成刷新的帧数。 */
                                ESP_LOGI(TAG, "Preview 240x320 -> 320x240 CW: %u.%u fps; avg get=%u ms convert=%u ms lock=%u ms",
                                         fps_tenths / 10, fps_tenths % 10,
                                         (unsigned)(capture_time_us / frames / 1000),
                                         (unsigned)(convert_time_us / frames / 1000),
                                         (unsigned)(lock_time_us / frames / 1000));
                                frames = 0;
                                capture_time_us = convert_time_us = lock_time_us = 0;
                                fps_started = xTaskGetTickCount();
                            }
                        }
                        else
                        {
                            failed = true;
                            lv_label_set_text(s_fps_label, "0.0FPS");
                            lv_label_set_text(s_status_label, "Invalid camera frame");
                            lv_obj_remove_flag(s_status_label, LV_OBJ_FLAG_HIDDEN);
                            lv_obj_remove_flag(s_retry_button, LV_OBJ_FLAG_HIDDEN);
                        }
                    }
                    s_graphics.unlock();
                }
            }
            else if (++capture_failures >= 3)
            {
                failed = true;
                camera_show_error("Capture failed");
            }
        }
        /* fb_get 由驱动帧队列唤醒；失败时等重试事件，正常取帧只让出一个 tick。 */
        xEventGroupWaitBits(s_events, CAMERA_CHANGED, pdTRUE, pdFALSE,
                            failed ? portMAX_DELAY : 1);
    }
}

desk_companion_status_t desk_camera_preview_start(const graphics_port_t *graphics,
                                                 desk_camera_event_callback_t event)
{
    if (s_events != NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    if (graphics == NULL || graphics->lock == NULL || graphics->unlock == NULL ||
        graphics->set_camera_landscape == NULL ||
        event == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    s_graphics = *graphics;
    s_event_callback = event;
    atomic_store(&s_open_requested, false);
    atomic_store(&s_stop_requested, false);
    atomic_store(&s_retry_requested, false);
    atomic_store(&s_lifecycle_active, false);
    s_events = xEventGroupCreate();
    if (s_events == NULL)
    {
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    /* GDMA/VSYNC 中断在初始化调用者所在核心分配，释放也在该任务完成。
     * 与相机驱动绑同一核心，避免驱动在 CPU1 而中断落在 Wi-Fi 所在 CPU0。 */
#if CONFIG_CAMERA_CORE1
    const BaseType_t camera_core = 1;
#elif CONFIG_CAMERA_CORE0
    const BaseType_t camera_core = 0;
#else
    const BaseType_t camera_core = tskNO_AFFINITY;
#endif
    if (xTaskCreatePinnedToCore(camera_task, "camera_preview", 4096, NULL, 3, &s_task, camera_core) != pdPASS)
    {
        vEventGroupDelete(s_events);
        s_events = NULL;
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    return DESK_COMPANION_STATUS_OK;
}

desk_companion_status_t desk_camera_preview_stop(void)
{
    if (s_events == NULL)
    {
        return DESK_COMPANION_STATUS_OK;
    }
    atomic_store(&s_stop_requested, true);
    atomic_store(&s_open_requested, false);
    xEventGroupSetBits(s_events, CAMERA_CHANGED);
    if (!(xEventGroupWaitBits(s_events, CAMERA_STOPPED, pdFALSE, pdTRUE, pdMS_TO_TICKS(10000)) & CAMERA_STOPPED))
    {
        return DESK_COMPANION_STATUS_TIMEOUT;
    }
    vTaskDelete(s_task);
    s_task = NULL;
    vEventGroupDelete(s_events);
    s_events = NULL;
    return DESK_COMPANION_STATUS_OK;
}
