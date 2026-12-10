/*
 * App 启动服务：管理扫码提示、首次激活、联网后的协议生命周期。
 * Vendor 事件/句柄不进入公开 BSP 接口，HTTP、MCP 和会话操作均在工作任务执行。
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Desk_Companion_xiaozhi_app.h"
#include "Desk_Companion_st7789p3.h"
#include "Desk_Companion_voice.h"
#include "Desk_Companion_voice_memory.h"
#include "desk_companion_reminder.h"
#include "desk_companion_camera_preview.h"
#include "desk_companion_camera_monitor.h"
#include "desk_companion_ota_model.h"
#include "desk_companion_ota_ui.h"
#include "desk_companion_self_test_ui.h"
#include "desk_companion_diagnostics_port.h"
#include "private/desk_companion_reminder_mcp.h"
#include "private/desk_companion_reminder_font.h"
#include "private/desk_companion_expression.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_mcp_engine.h"
#include "esp_xiaozhi_chat.h"
#include "esp_xiaozhi_info.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "sdkconfig.h"
#include "lvgl.h"

#define STARTUP_NETWORK_CHANGED BIT0
#define STARTUP_CHAT_CHANGED BIT1
#define STARTUP_STOP_REQUESTED BIT2
#define STARTUP_STOPPED BIT3
#define STARTUP_VOICE_WAKE BIT4
#define STARTUP_VOICE_DRAINED BIT5
#define STARTUP_VOICE_ERROR BIT6
#define STARTUP_REMINDER_CHANGED BIT7
#define STARTUP_RING_STOP BIT8
#define STARTUP_RING_SNOOZE BIT9
#define STARTUP_RING_SHUTDOWN BIT10
#define STARTUP_RING_STOPPED BIT11
#define STARTUP_AUDIO_CHANGED BIT12
#define STARTUP_AUDIO_CONTROL BIT13
#define STARTUP_AUDIO_STOPPED BIT14
#define STARTUP_MONITOR_CHANGED BIT15
#define STARTUP_MONITOR_READY BIT16
#define STARTUP_MONITOR_ERROR BIT17
#define STARTUP_REPROVISION_REQUESTED BIT18
#define STARTUP_AUDIO_QUIESCED BIT19
#define STARTUP_OTA_CHANGED BIT20
#define STARTUP_OTA_CHECK_STOPPED BIT21
#define STARTUP_WAKE_EVENTS (STARTUP_NETWORK_CHANGED | STARTUP_CHAT_CHANGED | STARTUP_STOP_REQUESTED | \
                            STARTUP_VOICE_WAKE | STARTUP_VOICE_DRAINED | STARTUP_VOICE_ERROR | STARTUP_REMINDER_CHANGED | \
                            STARTUP_AUDIO_CHANGED | STARTUP_MONITOR_CHANGED | STARTUP_MONITOR_READY | STARTUP_MONITOR_ERROR | \
                            STARTUP_REPROVISION_REQUESTED | STARTUP_OTA_CHANGED)
#define STARTUP_TASK_STACK_SIZE 8192
#define STARTUP_WIFI_CLICK_WINDOW_MS 1500

static const char *TAG = "desk_startup";
static EventGroupHandle_t s_events;
static TaskHandle_t s_task;
static esp_event_handler_instance_t s_chat_event_handler;
static portMUX_TYPE s_network_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_network_ready;
static uint32_t s_network_generation;
static bool s_chat_connected;
/* Wi-Fi 就绪不等于可用音频通道；完成本轮 TLS 连接和 hello 才启动本地音频。 */
static bool s_audio_transport_ready;
static uint32_t s_transport_generation;
static bool s_hybrid_active;
static bool s_transport_refresh;
static bool s_receiving_tts;
static bool s_wake_interrupted;
static bool s_goodbye;
static uint32_t s_tts_generation;
static uint32_t s_drained_generation;
/* 上传任务与工作任务串行访问 SDK 会话；清理前先移除对上传方的可见句柄。 */
static SemaphoreHandle_t s_media_mutex;
static SemaphoreHandle_t s_video_mutex;
/* 串行化 TTS start/stop、唤醒取消与会话清理，不在锁内执行网络请求。 */
static SemaphoreHandle_t s_tts_mutex;
static esp_xiaozhi_chat_handle_t s_media_handle;
static char s_qr_payload[160];
static graphics_port_t s_graphics;
static lv_obj_t *s_screen;
static lv_obj_t *s_volume_label;
static uint8_t s_wifi_click_count; /* 仅在 LVGL 图形锁内访问。 */
static uint32_t s_wifi_click_started;
static bool s_reprovision_requested;
static desk_companion_reprovision_callback_t s_reprovision;
static bool s_camera_ready;
/* MCP 由 App 显式持有，init 失败也不会与组件的所有权清理重复释放。 */
static esp_mcp_t *s_mcp;
static TaskHandle_t s_ring_task;
static bool s_voice_ready;
/* 心情和唤醒代号只在状态锁内交换；图形任务读取副本。 */
static char s_chat_emotion[DESK_EXPRESSION_NAME_SIZE] = "neutral";
static uint32_t s_expression_wake_generation;
static desk_expression_config_t s_expression_config = DESK_EXPRESSION_CONFIG_DEFAULT;
static uint32_t s_expression_applied_revision;
static uint32_t s_expression_acked_revision;
static bool s_audio_enabled;
static bool s_audio_stopping;
/* 监控资源可能在响铃抢占后尚未退出，与业务状态分开记录。 */
static bool s_monitor_live;
static desk_device_fsm_t s_device;
static int s_monitor_command; /* 1=start, 2=stop, 3=busy；仅通过网络锁交换。 */
static uint32_t s_monitor_playback_generation;
static TaskHandle_t s_audio_task;
static void *s_ota_check_task;
static QueueHandle_t s_ota_offers;
static desk_ota_manifest_t s_ota_offer;
static bool s_ota_available;
static uint32_t s_ota_retry_at;
static unsigned s_ota_failures;
static bool s_ota_validation_pending;
static uint32_t s_ota_validation_deadline;
static bool s_ota_validation_network_seen;
static bool s_ota_validation_voice_seen;
extern const uint8_t reminder_ring_start[] asm("_binary_reminder_ring_pcm_start");
extern const uint8_t reminder_ring_end[] asm("_binary_reminder_ring_pcm_end");
static void startup_protocol_voice_mode(desk_voice_mode_t mode);

static bool startup_ota_manifest_eligible(const desk_ota_manifest_t *manifest)
{
    return desk_ota_boot_healthy() && desk_ota_manifest_valid(manifest, desk_ota_current_version(), desk_ota_board_id(), desk_ota_chip(),
                                   desk_ota_assets_version(), desk_ota_slot_size(), desk_ota_service_url()) &&
           !desk_ota_version_blocked(manifest->version);
}

static void startup_ota_offer_info(const esp_xiaozhi_chat_info_t *info)
{
    if (!info->has_new_version || s_ota_offers == NULL || info->firmware_version == NULL ||
        info->firmware_url == NULL || info->firmware_sha256 == NULL || info->firmware_board == NULL ||
        info->firmware_chip == NULL)
    {
        return;
    }
    desk_ota_manifest_t manifest = {0};
    const char *sources[] = {info->firmware_version, info->firmware_url, info->firmware_sha256,
                            info->firmware_board, info->firmware_chip};
    char *destinations[] = {manifest.version, manifest.url, manifest.sha256, manifest.board, manifest.chip};
    const size_t capacities[] = {sizeof(manifest.version), sizeof(manifest.url), sizeof(manifest.sha256),
                                sizeof(manifest.board), sizeof(manifest.chip)};
    for (unsigned index = 0; index < 5; ++index)
    {
        if (strlen(sources[index]) >= capacities[index])
        {
            return;
        }
        snprintf(destinations[index], capacities[index], "%s", sources[index]);
    }
    manifest.size = info->firmware_size;
    manifest.assets_version = info->firmware_assets_version;
    manifest.schema = info->firmware_schema;
    if (startup_ota_manifest_eligible(&manifest))
    {
        xQueueOverwrite(s_ota_offers, &manifest);
        xEventGroupSetBits(s_events, STARTUP_OTA_CHANGED);
        ESP_LOGI(TAG, "OTA_OFFER target=%s; waiting for idle", manifest.version);
    }
}

static bool startup_ota_check_continue(void *context)
{
    (void)context;
    return !(xEventGroupGetBits(s_events) & STARTUP_STOP_REQUESTED);
}

static void startup_ota_check_worker(void *argument)
{
    (void)argument;
    uint32_t next_check = desk_ota_now_ms() + CONFIG_DESK_COMPANION_OTA_CHECK_INTERVAL_SECONDS * 1000U;
    for (;;)
    {
        if (xEventGroupGetBits(s_events) & STARTUP_STOP_REQUESTED)
        {
            xEventGroupSetBits(s_events, STARTUP_OTA_CHECK_STOPPED);
            vTaskSuspend(NULL);
        }
        if ((int32_t)(desk_ota_now_ms() - next_check) >= 0 &&
            desk_companion_xiaozhi_app_get_state() == DESK_DEVICE_IDLE)
        {
            desk_ota_manifest_t manifest;
            desk_companion_status_t status = desk_ota_check_release(&manifest, startup_ota_check_continue, NULL);
            next_check = desk_ota_now_ms() + (status == DESK_COMPANION_STATUS_OK || status == DESK_COMPANION_STATUS_NOT_FOUND ?
                         CONFIG_DESK_COMPANION_OTA_CHECK_INTERVAL_SECONDS * 1000U : 60000U);
            if (status == DESK_COMPANION_STATUS_OK)
            {
                /* 查询没有传输凭据写入，正在进行的聊天会话不会被更新票据打断。 */
                xQueueOverwrite(s_ota_offers, &manifest);
                xEventGroupSetBits(s_events, STARTUP_OTA_CHANGED);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

/* 状态模型不持有驱动资源；每次准入都读取同一把锁保护下的最新资源事实。 */
static desk_device_context_t startup_state_context_locked(void)
{
    return (desk_device_context_t){
        .ready = s_audio_enabled && s_voice_ready && s_network_ready && s_chat_connected &&
                 s_audio_transport_ready && !s_audio_stopping,
        .media_released = s_audio_enabled && !s_audio_stopping && !s_monitor_live,
        .camera_ready = s_camera_ready,
        .provisioning = s_qr_payload[0] != '\0',
    };
}

static bool startup_state_is_locked(desk_device_state_t state)
{
    desk_device_context_t context = startup_state_context_locked();
    return desk_device_fsm_get_state(&s_device, &context) == state;
}

static bool startup_state_can_locked(desk_device_event_t event)
{
    desk_device_context_t context = startup_state_context_locked();
    return desk_device_fsm_can(&s_device, event, &context);
}

static bool startup_state_dispatch_locked(desk_device_event_t event)
{
    desk_device_context_t context = startup_state_context_locked();
    return desk_device_fsm_dispatch(&s_device, event, &context);
}

desk_device_state_t desk_companion_xiaozhi_app_get_state(void)
{
    portENTER_CRITICAL(&s_network_lock);
    desk_device_context_t context = startup_state_context_locked();
    desk_device_state_t state = desk_device_fsm_get_state(&s_device, &context);
    portEXIT_CRITICAL(&s_network_lock);
    return state;
}

static void startup_expression_update_locked(void)
{
    char emotion[DESK_EXPRESSION_NAME_SIZE];
    portENTER_CRITICAL(&s_network_lock);
    desk_device_context_t context = startup_state_context_locked();
    desk_device_state_t state = desk_device_fsm_get_state(&s_device, &context);
    uint32_t wake_generation = s_expression_wake_generation;
    desk_expression_config_t config = s_expression_config;
    memcpy(emotion, s_chat_emotion, sizeof(emotion));
    portEXIT_CRITICAL(&s_network_lock);
    desk_expression_config_set(&config);
    desk_expression_update(state, context.ready, wake_generation, emotion);
    portENTER_CRITICAL(&s_network_lock);
    s_expression_applied_revision = config.revision;
    portEXIT_CRITICAL(&s_network_lock);
}

static void startup_expression_update(void)
{
    if (s_graphics.lock != NULL && s_graphics.lock(1000))
    {
        startup_expression_update_locked();
        s_graphics.unlock();
    }
}

static bool startup_conversation_active(void)
{
    portENTER_CRITICAL(&s_network_lock);
    bool active = desk_device_fsm_conversation_active(&s_device);
    portEXIT_CRITICAL(&s_network_lock);
    return active;
}

static void startup_state_log(desk_device_state_t *previous, uint32_t *generation)
{
    portENTER_CRITICAL(&s_network_lock);
    desk_device_context_t context = startup_state_context_locked();
    desk_device_state_t state = desk_device_fsm_get_state(&s_device, &context);
    uint32_t current_generation = s_device.generation;
    portEXIT_CRITICAL(&s_network_lock);
    if (state != *previous || current_generation != *generation)
    {
        ESP_LOGI(TAG, "Device state: %s -> %s (generation=%lu)", desk_device_state_name(*previous),
                 desk_device_state_name(state), (unsigned long)current_generation);
        *previous = state;
        *generation = current_generation;
    }
}

static void startup_reminder_notify(void)
{
    xEventGroupSetBits(s_events, STARTUP_REMINDER_CHANGED);
}

void desk_companion_xiaozhi_app_network_changed(bool ready, const char *qr_payload, void *context)
{
    (void)context;
    char payload[sizeof(s_qr_payload)] = {0};
    if (qr_payload != NULL)
    {
        size_t length = strnlen(qr_payload, sizeof(payload) - 1);
        memcpy(payload, qr_payload, length);
    }
    portENTER_CRITICAL(&s_network_lock);
    s_network_ready = ready;
    if (!ready)
    {
        s_audio_transport_ready = false;
    }
    else if (s_qr_payload[0] != '\0')
    {
        startup_state_dispatch_locked(DESK_DEVICE_EVENT_PROVISION_END);
    }
    s_network_generation++;
    if (qr_payload != NULL)
    {
        /* 网络回调的字符串在返回后不可持有，复制到启动任务的状态快照。 */
        memcpy(s_qr_payload, payload, sizeof(s_qr_payload));
    }
    else if (ready)
    {
        s_qr_payload[0] = '\0';
    }
    portEXIT_CRITICAL(&s_network_lock);
    desk_reminder_network_changed(ready);
    /* 事件线程只发通知，不执行 HTTP 请求或销毁传输客户端。 */
    xEventGroupSetBits(s_events, STARTUP_NETWORK_CHANGED | STARTUP_AUDIO_CONTROL);
}

static void startup_volume_clicked(lv_event_t *event)
{
    /* LVGL 在图形锁内分发点击；只更新音量目标，不等待音频任务。 */
    int step = (int)(intptr_t)lv_event_get_user_data(event);
    int volume = desk_companion_voice_get_volume() + step;
    if (volume < 0)
    {
        volume = 0;
    }
    if (volume > 100)
    {
        volume = 100;
    }
    desk_companion_voice_set_volume((uint8_t)volume);
    lv_label_set_text_fmt(s_volume_label, "Volume\n%d%%", volume);
}

static void startup_camera_event(desk_camera_event_t event)
{
    /* 相机回调只改目标状态；独立音频任务处理启停，不等待 HTTP/协议任务。 */
    if (xEventGroupGetBits(s_events) & STARTUP_STOP_REQUESTED)
    {
        return;
    }
    portENTER_CRITICAL(&s_network_lock);
    s_audio_enabled = event == DESK_CAMERA_CLOSED;
    startup_state_dispatch_locked(event == DESK_CAMERA_CLOSED ?
                                  DESK_DEVICE_EVENT_PREVIEW_CLOSED : DESK_DEVICE_EVENT_PREVIEW_OPEN);
    portEXIT_CRITICAL(&s_network_lock);
    xEventGroupSetBits(s_events, STARTUP_AUDIO_CHANGED | STARTUP_AUDIO_CONTROL);
}

static void startup_wifi_clicked(lv_event_t *event)
{
    lv_obj_t *label = lv_event_get_user_data(event);
    if (xEventGroupGetBits(s_events) & STARTUP_STOP_REQUESTED)
    {
        return;
    }
    uint32_t now = lv_tick_get();
    if (s_wifi_click_count == 0 || (uint32_t)(now - s_wifi_click_started) > STARTUP_WIFI_CLICK_WINDOW_MS)
    {
        s_wifi_click_count = 0;
        s_wifi_click_started = now;
    }
    lv_label_set_text(label, LV_SYMBOL_WIFI);
    portENTER_CRITICAL(&s_network_lock);
    bool busy = !startup_state_can_locked(DESK_DEVICE_EVENT_PROVISION_REQUEST) || s_receiving_tts;
    bool unavailable = s_reprovision == NULL || s_reprovision_requested ||
                       s_qr_payload[0] != '\0';
    bool request = false;
    if (!busy && !unavailable && ++s_wifi_click_count == 3)
    {
        s_reprovision_requested = request = true;
    }
    portEXIT_CRITICAL(&s_network_lock);
    if (busy || unavailable || request)
    {
        s_wifi_click_count = 0;
    }
    if (busy)
    {
        lv_label_set_text(label, "Busy");
        ESP_LOGI(TAG, "Wi-Fi reprovision rejected: device busy");
    }
    else if (request)
    {
        /* 点击回调只发通知，BLE 初始化、音频退出和会话清理均在工作任务执行。 */
        xEventGroupSetBits(s_events, STARTUP_REPROVISION_REQUESTED);
    }
}

static void startup_camera_clicked(lv_event_t *event)
{
    (void)event;
    portENTER_CRITICAL(&s_network_lock);
    bool busy = s_reprovision_requested || !startup_state_dispatch_locked(DESK_DEVICE_EVENT_PREVIEW_OPEN);
    portEXIT_CRITICAL(&s_network_lock);
    if (busy) return;
    desk_camera_preview_open();
    portENTER_CRITICAL(&s_network_lock);
    if (s_audio_enabled)
    {
        /* UI/旋转失败时没有 OPEN_REQUESTED 回调，撤销业务状态占用。 */
        startup_state_dispatch_locked(DESK_DEVICE_EVENT_PREVIEW_CANCEL);
    }
    portEXIT_CRITICAL(&s_network_lock);
}

static void startup_create_volume_controls(bool qr_visible)
{
    int32_t controls_width = qr_visible ? 148 : 220;
    int32_t button_width = qr_visible ? 40 : 56;
    lv_obj_t *controls = lv_obj_create(s_screen);
    lv_obj_set_size(controls, controls_width, 94);
    lv_obj_align(controls, qr_visible ? LV_ALIGN_BOTTOM_RIGHT : LV_ALIGN_BOTTOM_MID,
                 qr_visible ? -8 : 0, -6);
    lv_obj_remove_flag(controls, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_border_width(controls, 0, 0);
    lv_obj_set_style_pad_all(controls, 0, 0);
    lv_obj_set_style_bg_opa(controls, LV_OPA_TRANSP, 0);

    lv_obj_t *camera = lv_button_create(controls);
    lv_obj_set_size(camera, 52, 40);
    lv_obj_align(camera, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_add_event_cb(camera, startup_camera_clicked, LV_EVENT_CLICKED, NULL);
    if (!s_camera_ready)
    {
        lv_obj_add_state(camera, LV_STATE_DISABLED);
    }
    lv_obj_t *label = lv_label_create(camera);
    lv_label_set_text(label, LV_SYMBOL_VIDEO);
    lv_obj_center(label);

    lv_obj_t *volume_controls = lv_obj_create(controls);
    lv_obj_set_size(volume_controls, controls_width, 48);
    lv_obj_align(volume_controls, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_remove_flag(volume_controls, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_border_width(volume_controls, 0, 0);
    lv_obj_set_style_pad_all(volume_controls, 0, 0);
    lv_obj_set_style_bg_opa(volume_controls, LV_OPA_TRANSP, 0);
    s_volume_label = lv_label_create(volume_controls);
    lv_label_set_text_fmt(s_volume_label, "Volume\n%u%%", (unsigned)desk_companion_voice_get_volume());
    lv_obj_set_style_text_align(s_volume_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(s_volume_label);
    for (int i = 0; i < 2; ++i)
    {
        lv_obj_t *button = lv_button_create(volume_controls);
        lv_obj_set_size(button, button_width, 44);
        lv_obj_align(button, i == 0 ? LV_ALIGN_LEFT_MID : LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_add_event_cb(button, startup_volume_clicked, LV_EVENT_CLICKED,
                            (void *)(intptr_t)(i == 0 ? -10 : 10));
        lv_obj_t *label = lv_label_create(button);
        lv_label_set_text(label, i == 0 ? LV_SYMBOL_VOLUME_MID " -" : LV_SYMBOL_VOLUME_MAX " +");
        lv_obj_center(label);
    }
}

static void startup_show_status(const char *message, const char *qr_payload)
{
    portENTER_CRITICAL(&s_network_lock);
    bool ringing = startup_state_is_locked(DESK_DEVICE_RINGING);
    portEXIT_CRITICAL(&s_network_lock);
    if (ringing) return;
    if (s_graphics.lock == NULL || !s_graphics.lock(1000))
    {
        ESP_LOGW(TAG, "Display update unavailable; use serial monitor");
        return;
    }
    /* 响铃任务可能在等待图形锁期间切换界面，锁内再次检查。 */
    portENTER_CRITICAL(&s_network_lock);
    ringing = startup_state_is_locked(DESK_DEVICE_RINGING);
    portEXIT_CRITICAL(&s_network_lock);
    if (ringing)
    {
        s_graphics.unlock();
        return;
    }
    lv_obj_clean(s_screen);
    s_wifi_click_count = 0;
    lv_obj_t *wifi = lv_button_create(s_screen);
    lv_obj_set_size(wifi, 44, 32);
    lv_obj_align(wifi, LV_ALIGN_TOP_RIGHT, -4, 4);
    lv_obj_t *wifi_label = lv_label_create(wifi);
    lv_label_set_text(wifi_label, LV_SYMBOL_WIFI);
    lv_obj_center(wifi_label);
    lv_obj_add_event_cb(wifi, startup_wifi_clicked, LV_EVENT_CLICKED, wifi_label);
    lv_obj_t *label = lv_label_create(s_screen);
    lv_label_set_text(label, message);
    lv_obj_set_width(label, 220);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, 12);
    bool qr_visible = qr_payload != NULL && qr_payload[0] != '\0';
    if (qr_visible)
    {
        lv_obj_t *qr = lv_qrcode_create(s_screen);
        lv_qrcode_set_size(qr, 144);
        lv_qrcode_set_dark_color(qr, lv_color_black());
        lv_qrcode_set_light_color(qr, lv_color_white());
        lv_result_t result = lv_qrcode_update(qr, qr_payload, strlen(qr_payload));
        if (result != LV_RESULT_OK)
        {
            ESP_LOGW(TAG, "QR rendering failed; use serial QR fallback URL");
        }
        /* 二维码与控制区左右分列，横屏时不遮挡相机和音量按钮。 */
        lv_obj_align(qr, LV_ALIGN_TOP_LEFT, 12, 52);
        lv_obj_t *hint = lv_label_create(s_screen);
        lv_label_set_text(hint, "Scan QR to configure Wi-Fi");
        lv_obj_set_width(hint, 140);
        lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(hint, LV_ALIGN_TOP_RIGHT, -8, 60);
    }
    startup_create_volume_controls(qr_visible);
    startup_expression_update_locked();
    s_graphics.unlock();
    st7789p3_backlight_on();
}

static void startup_show_network_status(bool ready)
{
    char payload[sizeof(s_qr_payload)];
    portENTER_CRITICAL(&s_network_lock);
    memcpy(payload, s_qr_payload, sizeof(payload));
    portEXIT_CRITICAL(&s_network_lock);
    startup_show_status(ready ? "Wi-Fi connected\nChecking Xiaozhi service" :
                        payload[0] != '\0' ? "Configure Wi-Fi" : "Connecting to saved Wi-Fi", payload);
}

static bool startup_network_snapshot(uint32_t *generation)
{
    portENTER_CRITICAL(&s_network_lock);
    bool ready = s_network_ready;
    *generation = s_network_generation;
    portEXIT_CRITICAL(&s_network_lock);
    return ready;
}

static bool startup_network_is_current(uint32_t generation)
{
    uint32_t current;
    return startup_network_snapshot(&current) && current == generation;
}

static void startup_chat_event(void *argument, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    (void)argument;
    (void)base;
    (void)event_data;
    if (event_id == ESP_XIAOZHI_CHAT_EVENT_CONNECTED)
    {
        portENTER_CRITICAL(&s_network_lock);
        s_chat_connected = true;
        s_audio_transport_ready = false;
        s_transport_generation++;
        portEXIT_CRITICAL(&s_network_lock);
        xEventGroupSetBits(s_events, STARTUP_CHAT_CHANGED | STARTUP_AUDIO_CONTROL);
        ESP_LOGI(TAG, "Xiaozhi connected to server");
    }
    else if (event_id == ESP_XIAOZHI_CHAT_EVENT_DISCONNECTED)
    {
        portENTER_CRITICAL(&s_network_lock);
        s_chat_connected = false;
        s_audio_transport_ready = false;
        s_transport_refresh = s_hybrid_active;
        s_transport_generation++;
        portEXIT_CRITICAL(&s_network_lock);
        xEventGroupSetBits(s_events, STARTUP_CHAT_CHANGED | STARTUP_AUDIO_CONTROL);
        ESP_LOGW(TAG, "Xiaozhi disconnected; transport will reconnect while Wi-Fi is ready");
    }
    else if (event_id == ESP_XIAOZHI_CHAT_EVENT_SERVER_GOODBYE)
    {
        portENTER_CRITICAL(&s_network_lock);
        s_goodbye = true;
        s_audio_transport_ready = false;
        portEXIT_CRITICAL(&s_network_lock);
        xEventGroupSetBits(s_events, STARTUP_CHAT_CHANGED | STARTUP_AUDIO_CONTROL);
    }
}

static void startup_voice_event(desk_voice_event_t event, uint32_t playback_generation)
{
    portENTER_CRITICAL(&s_network_lock);
    bool monitoring = startup_state_is_locked(DESK_DEVICE_MONITORING) ||
                      startup_state_is_locked(DESK_DEVICE_MONITOR_STARTING);
    portEXIT_CRITICAL(&s_network_lock);
    if (monitoring && event == DESK_VOICE_ERROR)
    {
        xEventGroupSetBits(s_events, STARTUP_MONITOR_ERROR);
        return;
    }
    if (event == DESK_VOICE_WAKE_DETECTED)
    {
        xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
        portENTER_CRITICAL(&s_network_lock);
        bool interrupted = startup_state_is_locked(DESK_DEVICE_SPEAKING);
        if (!startup_state_dispatch_locked(DESK_DEVICE_EVENT_WAKE))
        {
            portEXIT_CRITICAL(&s_network_lock);
            xSemaphoreGive(s_tts_mutex);
            return;
        }
        s_wake_interrupted = interrupted;
        ++s_expression_wake_generation;
        strcpy(s_chat_emotion, s_expression_config.default_emotion);
        s_receiving_tts = false;
        s_tts_generation = UINT32_MAX;
        portEXIT_CRITICAL(&s_network_lock);
        /* 音频任务立即关断功放/清 DMA，不等 App 工作任务或服务器响应。 */
        desk_companion_voice_flush();
        xSemaphoreGive(s_tts_mutex);
        xEventGroupSetBits(s_events, STARTUP_RING_STOP);
    }
    else if (event == DESK_VOICE_PLAYBACK_DRAINED)
    {
        portENTER_CRITICAL(&s_network_lock);
        s_drained_generation = playback_generation;
        portEXIT_CRITICAL(&s_network_lock);
    }
    xEventGroupSetBits(s_events, event == DESK_VOICE_WAKE_DETECTED ? STARTUP_VOICE_WAKE :
                               event == DESK_VOICE_PLAYBACK_DRAINED ? STARTUP_VOICE_DRAINED : STARTUP_VOICE_ERROR);
}

static void startup_monitor_event(desk_camera_monitor_event_t event)
{
    xEventGroupSetBits(s_events, event == DESK_CAMERA_MONITOR_READY ?
                       STARTUP_MONITOR_READY : STARTUP_MONITOR_ERROR);
}

static desk_companion_status_t startup_monitor_frame(const uint8_t *data, size_t length,
                                                      desk_camera_monitor_send_timing_t *timing)
{
    int64_t lock_started = esp_timer_get_time();
    memset(timing, 0, sizeof(*timing));
    if (xSemaphoreTake(s_video_mutex, pdMS_TO_TICKS(1000)) != pdTRUE)
    {
        timing->lock_wait_us = (uint32_t)(esp_timer_get_time() - lock_started);
        return DESK_COMPANION_STATUS_TIMEOUT;
    }
    timing->lock_wait_us = (uint32_t)(esp_timer_get_time() - lock_started);
    portENTER_CRITICAL(&s_network_lock);
    bool connected = s_chat_connected && s_network_ready &&
                     (startup_state_is_locked(DESK_DEVICE_MONITORING) || startup_state_is_locked(DESK_DEVICE_MONITOR_STARTING));
    portEXIT_CRITICAL(&s_network_lock);
    int64_t send_started = esp_timer_get_time();
    esp_err_t error = connected && s_media_handle != 0 ?
                      esp_xiaozhi_chat_send_monitor_data(s_media_handle, data, length) : ESP_ERR_INVALID_STATE;
    timing->sdk_send_us = (uint32_t)(esp_timer_get_time() - send_started);
    xSemaphoreGive(s_video_mutex);
    return error == ESP_OK ? DESK_COMPANION_STATUS_OK : DESK_COMPANION_STATUS_IO;
}

static void startup_voice_encoded(const uint8_t *data, size_t length)
{
    if (xSemaphoreTake(s_media_mutex, pdMS_TO_TICKS(1000)) != pdTRUE)
    {
        startup_voice_event(DESK_VOICE_ERROR, 0);
        return;
    }
    portENTER_CRITICAL(&s_network_lock);
    bool monitor = startup_state_is_locked(DESK_DEVICE_MONITORING) && s_voice_ready && s_chat_connected && s_network_ready;
    bool upload = s_audio_enabled && s_voice_ready && startup_state_is_locked(DESK_DEVICE_LISTENING) && s_chat_connected && s_network_ready;
    portEXIT_CRITICAL(&s_network_lock);
    if (monitor && s_media_handle != 0 && length <= 4080)
    {
        uint8_t *packet = malloc(length + 4);
        if (packet != NULL)
        {
            memcpy(packet, "MUA0", 4);
            memcpy(packet + 4, data, length);
            esp_err_t error = esp_xiaozhi_chat_send_monitor_data(s_media_handle, packet, length + 4);
            free(packet);
            if (error != ESP_OK) xEventGroupSetBits(s_events, STARTUP_MONITOR_ERROR);
        }
    }
    else if (upload && s_media_handle != 0)
    {
        esp_err_t error = esp_xiaozhi_chat_send_audio_data(s_media_handle, (const char *)data, length);
        if (error != ESP_OK)
        {
            ESP_LOGW(TAG, "Voice upload failed: %s", esp_err_to_name(error));
            startup_voice_event(DESK_VOICE_ERROR, 0);
        }
    }
    xSemaphoreGive(s_media_mutex);
}

static void startup_voice_received(const uint8_t *data, int length, void *context)
{
    (void)context;
    /* 停止方通过同一锁撤销 ready，等待已经进入的接收方退出后才释放队列。 */
    xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
    portENTER_CRITICAL(&s_network_lock);
    bool accept = s_audio_enabled && s_voice_ready && s_receiving_tts &&
                  startup_state_is_locked(DESK_DEVICE_SPEAKING) && s_chat_connected && s_network_ready;
    uint32_t generation = s_tts_generation;
    portEXIT_CRITICAL(&s_network_lock);
    if (accept && length > 0 && desk_companion_voice_receive(data, (size_t)length, generation) != DESK_COMPANION_STATUS_OK)
    {
        startup_voice_event(DESK_VOICE_ERROR, 0);
    }
    xSemaphoreGive(s_tts_mutex);
}

static void startup_chat_callback(esp_xiaozhi_chat_event_t event,
                                  void *event_data, void *context)
{
    (void)context;
    if (event == ESP_XIAOZHI_CHAT_EVENT_MONITOR_CMD && event_data != NULL)
    {
        const char *op = event_data;
        portENTER_CRITICAL(&s_network_lock);
        if (strcmp(op, "start") == 0)
        {
            /* 同状态重复 start 不重启资源；准入先占用状态，阻止同时唤醒/配网。 */
            if (startup_state_is_locked(DESK_DEVICE_MONITOR_STARTING) || startup_state_is_locked(DESK_DEVICE_MONITORING))
            {
                portEXIT_CRITICAL(&s_network_lock);
                return;
            }
            s_monitor_command = !s_reprovision_requested &&
                                startup_state_dispatch_locked(DESK_DEVICE_EVENT_MONITOR_START) ? 1 : 3;
        }
        else
        {
            s_monitor_command = 2;
        }
        portEXIT_CRITICAL(&s_network_lock);
        xEventGroupSetBits(s_events, STARTUP_MONITOR_CHANGED);
    }
    else if (event == ESP_XIAOZHI_CHAT_EVENT_MONITOR_AUDIO && event_data != NULL)
    {
        const esp_xiaozhi_chat_monitor_audio_t *audio = event_data;
        xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
        portENTER_CRITICAL(&s_network_lock);
        bool accept = startup_state_is_locked(DESK_DEVICE_MONITORING) && s_voice_ready && s_chat_connected;
        uint32_t generation = s_monitor_playback_generation;
        portEXIT_CRITICAL(&s_network_lock);
        if (accept && desk_companion_voice_receive(audio->data, audio->length, generation) != DESK_COMPANION_STATUS_OK)
        {
            xEventGroupSetBits(s_events, STARTUP_MONITOR_ERROR);
        }
        xSemaphoreGive(s_tts_mutex);
    }
    else if (event == ESP_XIAOZHI_CHAT_EVENT_CHAT_ERROR && event_data != NULL)
    {
        const esp_xiaozhi_chat_error_info_t *error = event_data;
        ESP_LOGW(TAG, "Xiaozhi error: source=%s code=%s",
                 error->source != NULL ? error->source : "unknown", esp_err_to_name(error->code));
        desk_companion_voice_memory_log("chat_error");
        portENTER_CRITICAL(&s_network_lock);
        if (s_hybrid_active)
        {
            s_transport_refresh = true;
            s_audio_transport_ready = false;
        }
        portEXIT_CRITICAL(&s_network_lock);
        xEventGroupSetBits(s_events, STARTUP_CHAT_CHANGED | STARTUP_AUDIO_CONTROL);
    }
    else if (event == ESP_XIAOZHI_CHAT_EVENT_CHAT_TEXT && event_data != NULL)
    {
        const esp_xiaozhi_chat_text_data_t *text = event_data;
        ESP_LOGI(TAG, "Xiaozhi text: %s", text->text != NULL ? text->text : "");
        if (text->role == ESP_XIAOZHI_CHAT_TEXT_ROLE_USER && text->text != NULL && text->text[0] != '\0')
        {
            portENTER_CRITICAL(&s_network_lock);
            bool thinking = startup_state_dispatch_locked(DESK_DEVICE_EVENT_THINK);
            portEXIT_CRITICAL(&s_network_lock);
            if (thinking)
            {
                xEventGroupSetBits(s_events, STARTUP_CHAT_CHANGED);
            }
        }
    }
    else if (event == ESP_XIAOZHI_CHAT_EVENT_EXPRESSION_CONFIG && event_data != NULL)
    {
        const esp_xiaozhi_chat_expression_t *message = event_data;
        desk_expression_config_t config = {
            .revision = message->revision, .enabled = message->enabled,
            .auto_ready = message->auto_ready, .rearm_on_wake = message->rearm_on_wake,
        };
        strcpy(config.default_emotion, message->default_emotion);
        strcpy(config.listening, message->listening);
        strcpy(config.thinking, message->thinking);
        strcpy(config.speaking, message->speaking);
        if (desk_expression_config_valid(&config))
        {
            portENTER_CRITICAL(&s_network_lock);
            s_expression_config = config;
            s_expression_acked_revision = 0;
            portEXIT_CRITICAL(&s_network_lock);
            xEventGroupSetBits(s_events, STARTUP_CHAT_CHANGED);
            ESP_LOGI(TAG, "Web expression config received: revision=%lu", (unsigned long)config.revision);
        }
    }
    else if (event == ESP_XIAOZHI_CHAT_EVENT_CHAT_EMOJI && event_data != NULL)
    {
        const char *emotion = event_data;
        if (desk_expression_emotion_valid(emotion))
        {
            portENTER_CRITICAL(&s_network_lock);
            bool active = desk_device_fsm_conversation_active(&s_device);
            if (active)
            {
                strcpy(s_chat_emotion, emotion);
            }
            portEXIT_CRITICAL(&s_network_lock);
            if (active)
            {
                ESP_LOGI(TAG, "Backend chat emotion: %s", emotion);
                xEventGroupSetBits(s_events, STARTUP_CHAT_CHANGED);
            }
        }
    }
    else if (event == ESP_XIAOZHI_CHAT_EVENT_CHAT_TTS_STATE && event_data != NULL)
    {
        const esp_xiaozhi_chat_tts_state_t *tts = event_data;
        if (tts->state == ESP_XIAOZHI_CHAT_TTS_STATE_START)
        {
            xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
            portENTER_CRITICAL(&s_network_lock);
            bool accept = startup_state_dispatch_locked(DESK_DEVICE_EVENT_TTS_START);
            portEXIT_CRITICAL(&s_network_lock);
            if (!accept)
            {
                xSemaphoreGive(s_tts_mutex);
                return;
            }
            uint32_t playback_generation = desk_companion_voice_begin_playback();
            portENTER_CRITICAL(&s_network_lock);
            s_receiving_tts = startup_state_is_locked(DESK_DEVICE_SPEAKING) && s_audio_enabled;
            s_tts_generation = playback_generation;
            portEXIT_CRITICAL(&s_network_lock);
            xSemaphoreGive(s_tts_mutex);
            xEventGroupSetBits(s_events, STARTUP_CHAT_CHANGED);
            ESP_LOGI(TAG, "TTS started; AEC + wake interruption active, upload paused");
        }
        else if (tts->state == ESP_XIAOZHI_CHAT_TTS_STATE_STOP)
        {
            xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
            portENTER_CRITICAL(&s_network_lock);
            bool accept = s_audio_enabled && s_voice_ready && s_receiving_tts && startup_state_is_locked(DESK_DEVICE_SPEAKING);
            uint32_t generation = s_tts_generation;
            s_receiving_tts = false;
            portEXIT_CRITICAL(&s_network_lock);
            if (accept && desk_companion_voice_finish_playback(generation) != DESK_COMPANION_STATUS_OK)
            {
                startup_voice_event(DESK_VOICE_ERROR, 0);
            }
            xSemaphoreGive(s_tts_mutex);
        }
    }
}

static void startup_monitor_end(esp_xiaozhi_chat_handle_t handle, const char *reason)
{
    portENTER_CRITICAL(&s_network_lock);
    bool was_running = s_monitor_live || startup_state_is_locked(DESK_DEVICE_MONITORING) ||
                       startup_state_is_locked(DESK_DEVICE_MONITOR_STARTING) ||
                       startup_state_is_locked(DESK_DEVICE_MONITOR_STOPPING);
    startup_state_dispatch_locked(DESK_DEVICE_EVENT_MONITOR_STOP);
    s_monitor_command = 0;
    bool voice_ready = s_voice_ready;
    bool connected = s_chat_connected;
    bool ringing = startup_state_is_locked(DESK_DEVICE_RINGING);
    portEXIT_CRITICAL(&s_network_lock);
    if (!was_running) return;
    if (voice_ready && !ringing)
    {
        xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
        desk_companion_voice_set_mode(DESK_VOICE_PAUSED);
        desk_companion_voice_flush();
        xSemaphoreGive(s_tts_mutex);
    }
    desk_companion_status_t status = desk_camera_monitor_stop();
    portENTER_CRITICAL(&s_network_lock);
    s_monitor_live = status != DESK_COMPANION_STATUS_OK;
    if (!s_monitor_live)
    {
        startup_state_dispatch_locked(DESK_DEVICE_EVENT_MONITOR_STOPPED);
    }
    portEXIT_CRITICAL(&s_network_lock);
    if (status != DESK_COMPANION_STATUS_OK)
    {
        ESP_LOGW(TAG, "Monitor camera stop incomplete: %d", (int)status);
    }
    xSemaphoreTake(s_video_mutex, portMAX_DELAY);
    if (handle != 0) esp_xiaozhi_chat_stop_monitor_video(handle);
    xSemaphoreGive(s_video_mutex);
    if (connected && handle != 0)
    {
        esp_xiaozhi_chat_send_monitor_message(handle, reason == NULL ? "stopped" : "error", reason);
    }
    if (voice_ready && !ringing)
    {
        xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
        startup_protocol_voice_mode(DESK_VOICE_WAKE_STANDBY);
        xSemaphoreGive(s_tts_mutex);
    }
    ESP_LOGI(TAG, "Monitor ended");
}

static void startup_chat_release(esp_xiaozhi_chat_handle_t *handle)
{
    startup_monitor_end(*handle, "连接已断开");
    /* 先拒收旧会话的迟到音频，再取消队列和销毁 SDK。 */
    xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
    portENTER_CRITICAL(&s_network_lock);
    startup_state_dispatch_locked(DESK_DEVICE_EVENT_AUDIO_RESET);
    s_receiving_tts = false;
    s_audio_transport_ready = false;
    bool ringing = startup_state_is_locked(DESK_DEVICE_RINGING);
    bool voice_ready = s_voice_ready;
    if (!ringing)
    {
        s_wake_interrupted = false;
    }
    portEXIT_CRITICAL(&s_network_lock);
    if (!ringing && voice_ready)
    {
        desk_companion_voice_set_mode(DESK_VOICE_PAUSED);
        desk_companion_voice_flush();
    }
    xSemaphoreGive(s_tts_mutex);
    xEventGroupSetBits(s_events, STARTUP_AUDIO_CONTROL);
    xSemaphoreTake(s_media_mutex, portMAX_DELAY);
    xSemaphoreTake(s_video_mutex, portMAX_DELAY);
    s_media_handle = 0;
    xSemaphoreGive(s_video_mutex);
    xSemaphoreGive(s_media_mutex);
    if (*handle != 0)
    {
        /* deinit 内部先停止传输资源，随后由 App 释放独立持有的 MCP。 */
        esp_err_t error = esp_xiaozhi_chat_deinit(*handle);
        *handle = 0;
        if (error != ESP_OK)
        {
            ESP_LOGW(TAG, "Xiaozhi cleanup reported: %s", esp_err_to_name(error));
        }
    }
    if (s_mcp != NULL)
    {
        esp_mcp_destroy(s_mcp);
        s_mcp = NULL;
    }
    portENTER_CRITICAL(&s_network_lock);
    s_chat_connected = false;
    s_transport_refresh = false;
    s_hybrid_active = false;
    startup_state_dispatch_locked(DESK_DEVICE_EVENT_AUDIO_RESET);
    s_goodbye = false;
    s_tts_generation = UINT32_MAX;
    portEXIT_CRITICAL(&s_network_lock);
}

static bool startup_ota_reminders_clear(void)
{
    desk_reminder_store_t store;
    if (desk_reminder_snapshot(&store) != DESK_COMPANION_STATUS_OK)
    {
        return false;
    }
    int64_t now = desk_reminder_now();
    for (unsigned index = 0; index < DESK_REMINDER_CAPACITY; ++index)
    {
        const desk_reminder_item_t *item = &store.items[index];
        if (item->state == DESK_REMINDER_PENDING)
        {
            return false;
        }
        if (item->state == DESK_REMINDER_ACTIVE)
        {
            int64_t due = item->snooze_until > 0 ? item->snooze_until : item->next_fire;
            if (now < DESK_REMINDER_TIME_MIN || due <= now + 300)
            {
                return false;
            }
        }
    }
    return true;
}

static bool startup_ota_continue(void *context)
{
    uint32_t generation = *(uint32_t *)context;
    portENTER_CRITICAL(&s_network_lock);
    bool active = startup_state_is_locked(DESK_DEVICE_UPDATING) && s_network_ready &&
                  s_network_generation == generation;
    portEXIT_CRITICAL(&s_network_lock);
    return active && !(xEventGroupGetBits(s_events) & STARTUP_STOP_REQUESTED);
}

static bool startup_ota_validate(esp_xiaozhi_chat_handle_t *handle)
{
    if (!s_ota_validation_pending)
    {
        return false;
    }
    xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
    portENTER_CRITICAL(&s_network_lock);
    bool voice_started = s_voice_ready && s_network_ready && s_audio_transport_ready;
    bool accepted = voice_started && startup_state_dispatch_locked(DESK_DEVICE_EVENT_OTA_BEGIN);
    portEXIT_CRITICAL(&s_network_lock);
    xSemaphoreGive(s_tts_mutex);
    if (!accepted)
    {
        return false;
    }
    ESP_LOGI(TAG, "OTA_POST_BOOT_CHECK: Wi-Fi ready; voice started; reserving diagnostic hardware");
    xEventGroupClearBits(s_events, STARTUP_AUDIO_QUIESCED);
    xEventGroupSetBits(s_events, STARTUP_AUDIO_CONTROL);
    EventBits_t bits = xEventGroupWaitBits(s_events, STARTUP_AUDIO_QUIESCED | STARTUP_STOP_REQUESTED,
                                          pdFALSE, pdFALSE, pdMS_TO_TICKS(10000));
    if (!(bits & STARTUP_AUDIO_QUIESCED) || (bits & STARTUP_STOP_REQUESTED))
    {
        desk_ota_boot_complete(false, "Audio stop error");
        return true;
    }
    startup_chat_release(handle);
    portENTER_CRITICAL(&s_network_lock);
    s_audio_transport_ready = false;
    portEXIT_CRITICAL(&s_network_lock);
    desk_companion_status_t checked = desk_self_test_boot(&s_graphics);
    desk_companion_status_t confirmed = desk_ota_boot_complete(checked == DESK_COMPANION_STATUS_OK,
                                                               desk_self_test_last_errors());
    if (confirmed != DESK_COMPANION_STATUS_OK || !desk_diagnostics_can_resume())
    {
        /* 未确认的镜像继续保留独占状态，不能重启仍被诊断任务使用的硬件。 */
        ESP_LOGE(TAG, "OTA validation incomplete: check=%d confirm=%d", checked, confirmed);
        return true;
    }
    s_ota_validation_pending = false;
    desk_ota_report_result();
    desk_ota_ui_boot_result(&s_graphics);
    portENTER_CRITICAL(&s_network_lock);
    startup_state_dispatch_locked(DESK_DEVICE_EVENT_OTA_END);
    portEXIT_CRITICAL(&s_network_lock);
    xEventGroupSetBits(s_events, STARTUP_AUDIO_CONTROL | STARTUP_CHAT_CHANGED);
    return true;
}

static bool startup_ota_run(esp_xiaozhi_chat_handle_t *handle, uint32_t generation)
{
    if (!s_ota_available || (int32_t)(desk_ota_now_ms() - s_ota_retry_at) < 0 ||
        !startup_ota_manifest_eligible(&s_ota_offer) || !startup_ota_reminders_clear() || desk_ota_report_pending())
    {
        return false;
    }
    /* 与唤醒使用同一状态锁做一次准入：已收到唤醒的这一轮必须先完成对话。 */
    xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
    portENTER_CRITICAL(&s_network_lock);
    bool accepted = startup_state_dispatch_locked(DESK_DEVICE_EVENT_OTA_BEGIN);
    portEXIT_CRITICAL(&s_network_lock);
    xSemaphoreGive(s_tts_mutex);
    if (!accepted)
    {
        return false;
    }
    ESP_LOGI(TAG, "OTA_BEGIN_IDLE target=%s generation=%lu", s_ota_offer.version, (unsigned long)generation);
    xEventGroupClearBits(s_events, STARTUP_AUDIO_QUIESCED);
    xEventGroupSetBits(s_events, STARTUP_AUDIO_CONTROL);
    EventBits_t bits = xEventGroupWaitBits(s_events, STARTUP_AUDIO_QUIESCED | STARTUP_STOP_REQUESTED,
                                          pdFALSE, pdFALSE, pdMS_TO_TICKS(10000));
    desk_companion_status_t status = DESK_COMPANION_STATUS_TIMEOUT;
    if ((bits & STARTUP_AUDIO_QUIESCED) && !(bits & STARTUP_STOP_REQUESTED))
    {
        startup_chat_release(handle);
        portENTER_CRITICAL(&s_network_lock);
        s_audio_transport_ready = false;
        portEXIT_CRITICAL(&s_network_lock);
        if (desk_ota_ui_open(&s_graphics))
        {
            status = desk_ota_download(&s_ota_offer, desk_ota_ui_progress, startup_ota_continue, &generation);
            if (status == DESK_COMPANION_STATUS_OK)
            {
                vTaskDelay(pdMS_TO_TICKS(800));
                desk_ota_reboot();
            }
            desk_ota_record_t record;
            desk_ota_boot_record(&record);
            desk_ota_ui_error(record.reason[0] != '\0' ? record.reason : "Resource error");
            vTaskDelay(pdMS_TO_TICKS(3000));
            desk_ota_result_presented();
            desk_ota_ui_close();
        }
    }
    ++s_ota_failures;
    s_ota_retry_at = desk_ota_now_ms() + desk_ota_retry_delay_ms(s_ota_failures);
    portENTER_CRITICAL(&s_network_lock);
    startup_state_dispatch_locked(DESK_DEVICE_EVENT_OTA_END);
    portEXIT_CRITICAL(&s_network_lock);
    xEventGroupSetBits(s_events, STARTUP_AUDIO_CONTROL | STARTUP_CHAT_CHANGED);
    ESP_LOGW(TAG, "OTA attempt finished: status=%d; normal services will recover", status);
    return true;
}

static esp_err_t startup_chat_start(uint32_t generation,
                                    esp_xiaozhi_chat_handle_t *handle)
{
    esp_xiaozhi_chat_info_t info = {0};
    ESP_LOGI(TAG, "Fetching Xiaozhi info from configured OTA URL");
    desk_companion_voice_memory_log("before_get_info");
    esp_err_t error = esp_xiaozhi_chat_get_info(&info);
    if (error != ESP_OK)
    {
        ESP_LOGW(TAG, "Xiaozhi get_info failed: %s", esp_err_to_name(error));
        desk_companion_voice_memory_log("get_info_failed");
        startup_show_status("Service unavailable\nRetrying automatically", NULL);
        goto cleanup_info;
    }
    if (!startup_network_is_current(generation))
    {
        error = ESP_ERR_INVALID_STATE;
        goto cleanup_info;
    }
    if (info.has_activation_code || info.has_activation_challenge)
    {
        if (info.activation_message != NULL)
        {
            ESP_LOGW(TAG, "Activation: %s", info.activation_message);
        }
        if (info.has_activation_code && info.activation_code != NULL)
        {
            ESP_LOGW(TAG, "Activation code: %s; bind this device in your server console",
                     info.activation_code);
            char message[128];
            snprintf(message, sizeof(message), "Activate Xiaozhi\n\nCode: %s\n\nBind in server console", info.activation_code);
            startup_show_status(message, NULL);
        }
        else
        {
            ESP_LOGW(TAG, "Server requires challenge activation; check server binding requirements");
            startup_show_status("Activation required\nCheck server console", NULL);
        }
        /* 未绑定时不使用 NVS 中残留的传输配置；后台定期重新获取激活结果。 */
        error = ESP_ERR_INVALID_STATE;
        goto cleanup_info;
    }
    if (!info.has_mqtt_config && !info.has_websocket_config)
    {
        ESP_LOGW(TAG, "Server returned no MQTT or WebSocket configuration");
        startup_show_status("Server not configured\nCheck server console", NULL);
        error = ESP_ERR_NOT_FOUND;
        goto cleanup_info;
    }

    startup_ota_offer_info(&info);

    error = esp_mcp_create(&s_mcp);
    if (error != ESP_OK)
    {
        goto cleanup_info;
    }
    error = desk_reminder_mcp_register(s_mcp);
    if (error != ESP_OK)
    {
        startup_chat_release(handle);
        goto cleanup_info;
    }
    esp_xiaozhi_chat_config_t config = ESP_XIAOZHI_CHAT_DEFAULT_CONFIG();
    config.event_callback = startup_chat_callback;
    config.audio_callback = startup_voice_received;
    config.mcp_engine = s_mcp;
    config.owns_mcp_engine = false;
    config.has_mqtt_config = info.has_mqtt_config;
    config.has_websocket_config = info.has_websocket_config;
    config.mqtt_websocket = info.mqtt_websocket;
    portENTER_CRITICAL(&s_network_lock);
    s_hybrid_active = info.mqtt_websocket;
    portEXIT_CRITICAL(&s_network_lock);
    error = esp_xiaozhi_chat_init(&config, handle);
    if (error != ESP_OK)
    {
        startup_chat_release(handle);
        goto cleanup_info;
    }
    if (!startup_network_is_current(generation))
    {
        error = ESP_ERR_INVALID_STATE;
        startup_chat_release(handle);
        goto cleanup_info;
    }
    error = esp_xiaozhi_chat_start(*handle);
    if (error != ESP_OK)
    {
        ESP_LOGW(TAG, "Xiaozhi start failed: %s", esp_err_to_name(error));
        startup_chat_release(handle);
    }
    else
    {
        ESP_LOGI(TAG, "Xiaozhi initialized and started (%s); awaiting server connection",
                 config.mqtt_websocket ? "MQTT + WebSocket audio" :
                 config.has_mqtt_config ? "MQTT + UDP audio" : "WebSocket");
        startup_show_status("Xiaozhi started\nConnecting to server", NULL);
    }

cleanup_info:
    esp_xiaozhi_chat_free_info(&info);
    return error;
}

static void startup_ring_clicked(lv_event_t *event)
{
    xEventGroupSetBits(s_events, (EventBits_t)(uintptr_t)lv_event_get_user_data(event));
}

static void startup_show_reminder(const desk_reminder_item_t *item)
{
    if (s_graphics.lock == NULL || !s_graphics.lock(1000))
    {
        return;
    }
    desk_camera_preview_close();
    desk_expression_hide();
    lv_obj_clean(s_screen);
    s_volume_label = NULL;
    lv_obj_t *title = lv_label_create(s_screen);
    lv_obj_set_style_text_font(title, &desk_reminder_font, 0);
    lv_label_set_text(title, item->alarm ? "闹钟" : "事件提醒");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 12);
    lv_obj_t *viewport = lv_obj_create(s_screen);
    lv_obj_set_size(viewport, 288, 126);
    lv_obj_align(viewport, LV_ALIGN_TOP_MID, 0, 44);
    lv_obj_set_style_border_width(viewport, 0, 0);
    lv_obj_set_style_pad_all(viewport, 4, 0);
    lv_obj_set_scroll_dir(viewport, LV_DIR_VER);
    lv_obj_t *content = lv_label_create(viewport);
    lv_obj_set_style_text_font(content, &desk_reminder_font, 0);
    lv_obj_set_width(content, 276);
    lv_obj_set_style_text_align(content, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(content, item->text);
    lv_obj_align(content, LV_ALIGN_TOP_MID, 0, 0);
    /* 较长内容允许滚动；两个操作按钮在横屏底部并排显示。 */
    for (int i = 0; i < 2; ++i)
    {
        lv_obj_t *button = lv_button_create(s_screen);
        lv_obj_set_size(button, 142, 42);
        lv_obj_align(button, i == 0 ? LV_ALIGN_BOTTOM_LEFT : LV_ALIGN_BOTTOM_RIGHT,
                     i == 0 ? 12 : -12, -8);
        lv_obj_add_event_cb(button, startup_ring_clicked, LV_EVENT_CLICKED,
            (void *)(uintptr_t)(i == 0 ? STARTUP_RING_STOP : STARTUP_RING_SNOOZE));
        lv_obj_t *label = lv_label_create(button);
        lv_obj_set_style_text_font(label, &desk_reminder_font, 0);
        lv_label_set_text(label, i == 0 ? "停止" : "10 分钟后再提醒");
        lv_obj_center(label);
    }
    s_graphics.unlock();
    st7789p3_backlight_on();
}

/* 独立任务保证 HTTP 重试、会话建立或断网清理不拖延响铃和停止操作。 */
static void startup_ring_task(void *argument)
{
    (void)argument;
    desk_reminder_item_t item = {0};
    bool active = false;
    bool finishing = false;
    bool snooze = false;
    TickType_t started = 0;
    TickType_t next_ring = 0;
    for (;;)
    {
        EventBits_t bits = xEventGroupClearBits(s_events, STARTUP_RING_STOP | STARTUP_RING_SNOOZE);
        if (bits & (STARTUP_RING_SHUTDOWN | STARTUP_STOP_REQUESTED))
        {
            xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
            portENTER_CRITICAL(&s_network_lock);
            bool voice_ready = s_voice_ready;
            startup_state_dispatch_locked(DESK_DEVICE_EVENT_RING_END);
            portEXIT_CRITICAL(&s_network_lock);
            if (voice_ready)
            {
                desk_companion_voice_flush();
            }
            xSemaphoreGive(s_tts_mutex);
            xEventGroupSetBits(s_events, STARTUP_RING_STOPPED);
            vTaskSuspend(NULL);
        }
        portENTER_CRITICAL(&s_network_lock);
        bool woke = desk_device_fsm_wake_pending(&s_device);
        portEXIT_CRITICAL(&s_network_lock);
        if (!active && !woke)
        {
            xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
            portENTER_CRITICAL(&s_network_lock);
            bool blocked = !startup_state_can_locked(DESK_DEVICE_EVENT_RING_START);
            portEXIT_CRITICAL(&s_network_lock);
            if (blocked || !desk_reminder_take_pending(&item))
            {
                xSemaphoreGive(s_tts_mutex);
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            portENTER_CRITICAL(&s_network_lock);
            bool admitted = startup_state_dispatch_locked(DESK_DEVICE_EVENT_RING_START);
            if (!admitted)
            {
                portEXIT_CRITICAL(&s_network_lock);
                /* 领取期间到来的配网/唤醒事件可能改变准入，归还提醒供稍后重试。 */
                desk_reminder_release_pending(item.id);
                xSemaphoreGive(s_tts_mutex);
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            s_receiving_tts = false;
            s_wake_interrupted = false;
            s_tts_generation = UINT32_MAX;
            bool voice_ready = s_voice_ready;
            portEXIT_CRITICAL(&s_network_lock);
            if (voice_ready)
            {
                desk_companion_voice_flush();
            }
            xSemaphoreGive(s_tts_mutex);
            active = true;
            bits &= ~(STARTUP_RING_STOP | STARTUP_RING_SNOOZE);
            woke = false;
            finishing = false;
            started = next_ring = xTaskGetTickCount();
            startup_show_reminder(&item);
            startup_reminder_notify();
            ESP_LOGI(TAG, "Reminder %lu ringing: %s", (unsigned long)item.id, item.text);
        }
        if (active)
        {
            if (!desk_reminder_pending_current(item.id))
            {
                finishing = true; /* MCP 修改、删除或延后已持久化，不重复确认。 */
            }
            if (!finishing && ((bits & (STARTUP_RING_STOP | STARTUP_RING_SNOOZE)) || woke ||
                (uint32_t)(xTaskGetTickCount() - started) >= pdMS_TO_TICKS(60000)))
            {
                finishing = true;
                snooze = !woke && (bits & STARTUP_RING_SNOOZE) && !(bits & STARTUP_RING_STOP);
                ESP_LOGI(TAG, "Reminder %lu finishing: stop=%d snooze=%d wake=%d timeout=%d",
                    (unsigned long)item.id, (bits & STARTUP_RING_STOP) != 0, snooze, woke,
                    (uint32_t)(xTaskGetTickCount() - started) >= pdMS_TO_TICKS(60000));
            }
            if (finishing)
            {
                xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
                portENTER_CRITICAL(&s_network_lock);
                bool voice_ready = s_voice_ready && s_audio_enabled;
                portEXIT_CRITICAL(&s_network_lock);
                if (voice_ready)
                {
                    desk_companion_voice_flush();
                    desk_companion_voice_set_mode(DESK_VOICE_WAKE_STANDBY);
                }
                xSemaphoreGive(s_tts_mutex);
                desk_companion_status_t status = DESK_COMPANION_STATUS_OK;
                if (desk_reminder_pending_current(item.id))
                {
                    status = desk_reminder_execute(snooze ? DESK_REMINDER_SNOOZE : DESK_REMINDER_ACK, &item, snooze ? 600 : 0);
                }
                if (status == DESK_COMPANION_STATUS_OK)
                {
                    ESP_LOGI(TAG, "Reminder %lu finish saved", (unsigned long)item.id);
                    portENTER_CRITICAL(&s_network_lock);
                    startup_state_dispatch_locked(DESK_DEVICE_EVENT_RING_END);
                    if (s_qr_payload[0] != '\0')
                    {
                        startup_state_dispatch_locked(DESK_DEVICE_EVENT_PROVISION_STARTED);
                    }
                    woke = desk_device_fsm_wake_pending(&s_device);
                    portEXIT_CRITICAL(&s_network_lock);
                    active = false;
                    startup_show_status(snooze ? "Snoozed" : "Reminder finished", NULL);
                    snooze = false;
                    xEventGroupSetBits(s_events, STARTUP_REMINDER_CHANGED | (woke ? STARTUP_VOICE_WAKE : 0));
                }
                else
                {
                    ESP_LOGW(TAG, "Reminder finish save failed: %d; silent retry", (int)status);
                    vTaskDelay(pdMS_TO_TICKS(900));
                }
            }
            else if ((int32_t)(xTaskGetTickCount() - next_ring) >= 0)
            {
                xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
                portENTER_CRITICAL(&s_network_lock);
                woke = desk_device_fsm_wake_pending(&s_device);
                bool voice_ready = s_voice_ready && s_audio_enabled;
                portEXIT_CRITICAL(&s_network_lock);
                if (!woke && voice_ready)
                {
                    uint32_t generation = desk_companion_voice_begin_playback();
                    const int16_t *samples = (const int16_t *)reminder_ring_start;
                    size_t remaining = (reminder_ring_end - reminder_ring_start) / sizeof(int16_t);
                    while (remaining > 0)
                    {
                        size_t count = remaining > 1920 ? 1920 : remaining;
                        if (desk_companion_voice_receive_pcm(samples, count, generation) != DESK_COMPANION_STATUS_OK)
                        {
                            break;
                        }
                        samples += count;
                        remaining -= count;
                    }
                    desk_companion_voice_finish_playback(generation);
                }
                xSemaphoreGive(s_tts_mutex);
                next_ring = xTaskGetTickCount() + pdMS_TO_TICKS(1500);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

/* 调用方持有 TTS 锁，本地铃声拥有播放通道期间不接受会话模式切换。 */
static void startup_protocol_voice_mode(desk_voice_mode_t mode)
{
    portENTER_CRITICAL(&s_network_lock);
    bool ringing = startup_state_is_locked(DESK_DEVICE_RINGING);
    bool voice_ready = s_voice_ready && s_audio_enabled;
    bool mode_matches = mode == DESK_VOICE_PAUSED ||
                        (mode == DESK_VOICE_WAKE_STANDBY &&
                         (startup_state_is_locked(DESK_DEVICE_IDLE) || startup_state_is_locked(DESK_DEVICE_CONNECTING))) ||
                        (mode == DESK_VOICE_LISTENING && startup_state_is_locked(DESK_DEVICE_LISTENING)) ||
                        (mode == DESK_VOICE_SPEAKING && startup_state_is_locked(DESK_DEVICE_SPEAKING));
    portEXIT_CRITICAL(&s_network_lock);
    if (!ringing && voice_ready && mode_matches)
    {
        desk_companion_voice_set_mode(mode);
    }
}

static void startup_protocol_voice_flush(void)
{
    portENTER_CRITICAL(&s_network_lock);
    bool ringing = startup_state_is_locked(DESK_DEVICE_RINGING);
    bool voice_ready = s_voice_ready;
    portEXIT_CRITICAL(&s_network_lock);
    if (!ringing && voice_ready)
    {
        desk_companion_voice_flush();
    }
}

/* 音频生命周期由单一任务拥有；网络任务可以阻塞请求，触摸切换仍能及时处理。 */
static void startup_audio_task(void *argument)
{
    (void)argument;
    bool voice_live = false;
    for (;;)
    {
        /* 清通知后读取目标，避免丢失读取过程中发生的相机打开/退出事件。 */
        xEventGroupClearBits(s_events, STARTUP_AUDIO_CONTROL);
        bool stopping = (xEventGroupGetBits(s_events) & STARTUP_STOP_REQUESTED) != 0;
        portENTER_CRITICAL(&s_network_lock);
        bool enabled = s_audio_enabled;
        bool network_ready = s_network_ready;
        bool transport_ready = s_audio_transport_ready;
        bool audio_stopping = s_audio_stopping;
        bool reprovisioning = startup_state_is_locked(DESK_DEVICE_PROVISIONING);
        bool updating = startup_state_is_locked(DESK_DEVICE_UPDATING);
        portEXIT_CRITICAL(&s_network_lock);
        if (voice_live && (!enabled || !network_ready || !transport_ready || stopping || audio_stopping || reprovisioning || updating))
        {
            xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
            portENTER_CRITICAL(&s_network_lock);
            s_voice_ready = false;
            s_audio_stopping = true;
            startup_state_dispatch_locked(DESK_DEVICE_EVENT_AUDIO_RESET);
            s_receiving_tts = s_wake_interrupted = false;
            s_tts_generation = UINT32_MAX;
            portEXIT_CRITICAL(&s_network_lock);
            desk_companion_voice_set_mode(DESK_VOICE_PAUSED);
            desk_companion_voice_flush();
            xSemaphoreGive(s_tts_mutex);
            /* 音频回调也可能取 TTS 锁，等待全部任务退出时必须在锁外。 */
            desk_companion_status_t status = desk_companion_voice_stop();
            if (status != DESK_COMPANION_STATUS_OK)
            {
                ESP_LOGW(TAG, "Audio stop incomplete: status=%d; preserving resources for retry", (int)status);
                /* stop 位为电平请求；重试间隔只等控制通知，避免 stop 位造成忙循环。 */
                xEventGroupWaitBits(s_events, STARTUP_AUDIO_CONTROL, pdFALSE, pdFALSE, pdMS_TO_TICKS(1000));
                continue;
            }
            voice_live = false;
            portENTER_CRITICAL(&s_network_lock);
            s_audio_stopping = false;
            portEXIT_CRITICAL(&s_network_lock);
            xEventGroupSetBits(s_events, STARTUP_AUDIO_CHANGED);
            ESP_LOGI(TAG, "Audio OFF: capture/process/upload/decode/play tasks and I2S released");
            desk_companion_voice_memory_log("audio_disabled");
            /* 启停可能耗时，重新读取最新目标后再决定通知相机或恢复音频。 */
            continue;
        }
        if (stopping)
        {
            xEventGroupSetBits(s_events, STARTUP_AUDIO_STOPPED);
            vTaskSuspend(NULL);
        }
        if (reprovisioning || updating)
        {
            /* 只有 voice_stop 成功且全部音频任务退出后才确认可分配 BLE 资源。 */
            xEventGroupSetBits(s_events, STARTUP_AUDIO_QUIESCED);
        }
        else if (!enabled)
        {
            desk_camera_preview_audio_stopped();
        }
        else if (!voice_live && network_ready && transport_ready && !updating)
        {
            /* TLS/hello 与持续采集分阶段执行，避免建连时抢占 AFE 或撑满麦克风队列。 */
            desk_companion_voice_memory_log("before_voice_start");
            desk_companion_status_t status = desk_companion_voice_start(startup_voice_encoded, startup_voice_event);
            if (status != DESK_COMPANION_STATUS_OK)
            {
                ESP_LOGW(TAG, "Voice startup failed: status=%d; retrying", (int)status);
                xEventGroupSetBits(s_events, STARTUP_AUDIO_CHANGED);
                xEventGroupWaitBits(s_events, STARTUP_AUDIO_CONTROL | STARTUP_STOP_REQUESTED, pdFALSE, pdFALSE,
                                    pdMS_TO_TICKS(CONFIG_DESK_COMPANION_XIAOZHI_RETRY_INTERVAL_MS));
                continue;
            }
            voice_live = true;
            portENTER_CRITICAL(&s_network_lock);
            s_voice_ready = s_audio_enabled && s_network_ready && s_audio_transport_ready && !startup_state_is_locked(DESK_DEVICE_PROVISIONING);
            portEXIT_CRITICAL(&s_network_lock);
            xEventGroupSetBits(s_events, STARTUP_AUDIO_CHANGED);
            ESP_LOGI(TAG, "Audio ON: capture and playback restored");
            continue;
        }
        xEventGroupWaitBits(s_events, STARTUP_AUDIO_CONTROL | STARTUP_STOP_REQUESTED, pdFALSE, pdFALSE, portMAX_DELAY);
    }
}

static bool startup_reprovision(esp_xiaozhi_chat_handle_t *handle)
{
    /* 与唤醒/TTS/响铃使用同一把锁，准入与占用切换必须是一次原子业务操作。 */
    xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
    portENTER_CRITICAL(&s_network_lock);
    s_reprovision_requested = false;
    bool allowed = s_reprovision != NULL && !s_receiving_tts &&
                   startup_state_dispatch_locked(DESK_DEVICE_EVENT_PROVISION_REQUEST);
    if (allowed)
    {
        s_audio_transport_ready = false;
    }
    portEXIT_CRITICAL(&s_network_lock);
    xSemaphoreGive(s_tts_mutex);
    if (!allowed)
    {
        ESP_LOGI(TAG, "Wi-Fi reprovision rejected: device state changed before admission");
        return false;
    }
    startup_show_status("Preparing Wi-Fi setup...", NULL);
    xEventGroupClearBits(s_events, STARTUP_AUDIO_QUIESCED);
    xEventGroupSetBits(s_events, STARTUP_AUDIO_CONTROL);
    startup_chat_release(handle);
    EventBits_t bits = xEventGroupWaitBits(s_events, STARTUP_AUDIO_QUIESCED | STARTUP_STOP_REQUESTED,
                                          pdFALSE, pdFALSE, pdMS_TO_TICKS(20000));
    desk_companion_status_t status = DESK_COMPANION_STATUS_TIMEOUT;
    if ((bits & STARTUP_AUDIO_QUIESCED) && !(bits & STARTUP_STOP_REQUESTED))
    {
        status = s_reprovision();
    }
    if (status != DESK_COMPANION_STATUS_OK)
    {
        portENTER_CRITICAL(&s_network_lock);
        startup_state_dispatch_locked(DESK_DEVICE_EVENT_PROVISION_END);
        portEXIT_CRITICAL(&s_network_lock);
        xEventGroupSetBits(s_events, STARTUP_AUDIO_CONTROL);
        ESP_LOGW(TAG, "Wi-Fi reprovision failed: status=%d", (int)status);
        if (!(bits & STARTUP_STOP_REQUESTED))
        {
            startup_show_status("Wi-Fi setup failed\nTap Wi-Fi 3 times to retry", NULL);
        }
    }
    return true;
}

static void startup_task(void *argument)
{
    (void)argument;
#if CONFIG_DESK_COMPANION_CAMERA_AUTO_OPEN
    if (s_camera_ready && s_graphics.lock != NULL)
    {
        /* 与点击入口共用页面和音频交接；所有启动任务已创建后再打开相机。 */
        if (s_graphics.lock(1000))
        {
            startup_camera_clicked(NULL);
            s_graphics.unlock();
            ESP_LOGI(TAG, "Camera preview opened automatically after boot");
        }
        else
        {
            ESP_LOGW(TAG, "Camera auto-open skipped: graphics lock unavailable");
        }
    }
#endif
    esp_xiaozhi_chat_handle_t handle = 0;
    uint32_t session_generation = 0;
    uint32_t displayed_generation = UINT32_MAX;
    uint32_t channel_generation = UINT32_MAX;
    bool channel_ready = false;
    TickType_t conversation_deadline = 0;
    int shown_state = -1;
    desk_device_state_t logged_state = DESK_DEVICE_STOPPED;
    uint32_t logged_generation = 0;
    uint32_t report_retry_at = 0;
    bool boot_result_shown = false;
    for (;;)
    {
        startup_state_log(&logged_state, &logged_generation);
        if (xEventGroupGetBits(s_events) & STARTUP_STOP_REQUESTED)
        {
            startup_chat_release(&handle);
            xEventGroupSetBits(s_events, STARTUP_STOPPED);
            vTaskDelete(NULL);
        }
        uint32_t now_ms = desk_ota_now_ms();
        TickType_t idle_wait = s_ota_validation_pending ? pdMS_TO_TICKS(1000) : portMAX_DELAY;
        if (s_ota_validation_pending)
        {
            portENTER_CRITICAL(&s_network_lock);
            bool ready = s_network_ready;
            bool voice_started = s_voice_ready;
            portEXIT_CRITICAL(&s_network_lock);
            s_ota_validation_voice_seen |= voice_started;
            if (ready && !s_ota_validation_network_seen)
            {
                s_ota_validation_network_seen = true;
                s_ota_validation_deadline = now_ms + 120000U;
            }
            if (!s_ota_validation_voice_seen && (int32_t)(now_ms - s_ota_validation_deadline) >= 0)
            {
                desk_ota_boot_complete(false, ready ? "Voice startup timeout" : "Wi-Fi timeout");
            }
        }
        else if ((int32_t)(now_ms - report_retry_at) >= 0 &&
                 (desk_companion_xiaozhi_app_get_state() == DESK_DEVICE_IDLE ||
                  desk_companion_xiaozhi_app_get_state() == DESK_DEVICE_CONNECTING))
        {
            desk_ota_report_result();
            report_retry_at = now_ms + 60000U;
        }
        /* 先清通知，再读状态，避免状态快照后到来的事件被清掉。 */
        EventBits_t pending = xEventGroupClearBits(s_events, STARTUP_WAKE_EVENTS & ~STARTUP_STOP_REQUESTED);
        desk_ota_manifest_t offered;
        if (s_ota_offers != NULL && xQueueReceive(s_ota_offers, &offered, 0) == pdTRUE &&
            startup_ota_manifest_eligible(&offered))
        {
            if (!s_ota_available || strcmp(s_ota_offer.version, offered.version) != 0)
            {
                s_ota_failures = 0;
                s_ota_retry_at = desk_ota_now_ms();
            }
            s_ota_offer = offered;
            s_ota_available = true;
        }
        /* 自动/手动 BLE 通知也经过同一业务切换；响铃结束前不抢走其状态。 */
        xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
        portENTER_CRITICAL(&s_network_lock);
        bool provisioning = s_qr_payload[0] != '\0';
        if (provisioning)
        {
            startup_state_dispatch_locked(DESK_DEVICE_EVENT_PROVISION_STARTED);
        }
        bool close_preview = provisioning && !s_audio_enabled && !startup_state_is_locked(DESK_DEVICE_RINGING);
        portEXIT_CRITICAL(&s_network_lock);
        xSemaphoreGive(s_tts_mutex);
        if (close_preview && s_graphics.lock != NULL && s_graphics.lock(1000))
        {
            desk_camera_preview_close();
            s_graphics.unlock();
        }
        if ((pending & STARTUP_REPROVISION_REQUESTED) && startup_reprovision(&handle))
        {
            if (handle == 0)
            {
                channel_ready = false;
                shown_state = -1;
                displayed_generation = UINT32_MAX;
            }
            continue;
        }
        portENTER_CRITICAL(&s_network_lock);
        bool audio_enabled = s_audio_enabled;
        bool voice_ready = s_voice_ready;
        portEXIT_CRITICAL(&s_network_lock);
        if (pending & STARTUP_AUDIO_CHANGED)
        {
            /* 音频任务已通过 AUDIO_RESET 清理旧对话，保留重建后刚到来的唤醒事件。 */
            shown_state = -1;
        }
        uint32_t generation;
        bool ready = startup_network_snapshot(&generation);
        portENTER_CRITICAL(&s_network_lock);
        bool refresh = s_transport_refresh;
        portEXIT_CRITICAL(&s_network_lock);
        if (handle != 0 && (!ready || session_generation != generation || refresh))
        {
            startup_chat_release(&handle);
            channel_ready = false;
            shown_state = -1;
        }
        portENTER_CRITICAL(&s_network_lock);
        bool ringing = startup_state_is_locked(DESK_DEVICE_RINGING);
        bool monitor_running = startup_state_is_locked(DESK_DEVICE_MONITORING) || startup_state_is_locked(DESK_DEVICE_MONITOR_STARTING);
        bool monitor_cleanup = s_monitor_live && !monitor_running;
        portEXIT_CRITICAL(&s_network_lock);
        if (monitor_cleanup)
        {
            startup_monitor_end(handle, ringing ? "设备正在响铃" : "设备正在切换状态");
        }
        if (ringing)
        {
            shown_state = -1;
            xEventGroupWaitBits(s_events, STARTUP_WAKE_EVENTS, pdFALSE, pdFALSE, pdMS_TO_TICKS(100));
            continue;
        }
        if (pending & STARTUP_REMINDER_CHANGED) shown_state = -1;
        if (!ready)
        {
            portENTER_CRITICAL(&s_network_lock);
            startup_state_dispatch_locked(DESK_DEVICE_EVENT_AUDIO_RESET);
            s_wake_interrupted = false;
            portEXIT_CRITICAL(&s_network_lock);
            startup_show_network_status(false);
            xEventGroupWaitBits(s_events, STARTUP_WAKE_EVENTS,
                                pdFALSE, pdFALSE, monitor_cleanup ? pdMS_TO_TICKS(1000) : idle_wait);
            continue;
        }
        if (!audio_enabled)
        {
            if (monitor_running)
            {
                startup_monitor_end(handle, "本地相机预览中");
            }
            /* 本地启停由音频任务执行，网络通知在此异步完成，不延迟相机初始化。 */
            if (shown_state != DESK_DEVICE_CAMERA_PREVIEW)
            {
                xSemaphoreTake(s_media_mutex, portMAX_DELAY);
                if (handle != 0 && channel_ready)
                {
                    esp_xiaozhi_chat_send_stop_listening(handle);
                    esp_xiaozhi_chat_send_abort_speaking(handle, ESP_XIAOZHI_CHAT_ABORT_SPEAKING_REASON_STOP_LISTENING);
                }
                xSemaphoreGive(s_media_mutex);
                startup_show_status("Camera preview", NULL);
                shown_state = DESK_DEVICE_CAMERA_PREVIEW;
            }
            xEventGroupWaitBits(s_events, STARTUP_WAKE_EVENTS, pdFALSE, pdFALSE, idle_wait);
            continue;
        }
        if (handle != 0)
        {
            portENTER_CRITICAL(&s_network_lock);
            bool connected = s_chat_connected;
            bool speaking = startup_state_is_locked(DESK_DEVICE_SPEAKING);
            bool goodbye = s_goodbye;
            uint32_t transport_generation = s_transport_generation;
            s_goodbye = false;
            portEXIT_CRITICAL(&s_network_lock);
            if (!connected || goodbye || channel_generation != transport_generation)
            {
                channel_ready = false;
                portENTER_CRITICAL(&s_network_lock);
                s_audio_transport_ready = false;
                portEXIT_CRITICAL(&s_network_lock);
                xEventGroupSetBits(s_events, STARTUP_AUDIO_CONTROL);

                xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
                startup_protocol_voice_mode(DESK_VOICE_PAUSED);
                startup_protocol_voice_flush();
                portENTER_CRITICAL(&s_network_lock);
                startup_state_dispatch_locked(DESK_DEVICE_EVENT_AUDIO_RESET);
                s_receiving_tts = false;
                if (!startup_state_is_locked(DESK_DEVICE_RINGING))
                {
                    s_wake_interrupted = false;
                }
                s_tts_generation = UINT32_MAX;
                portEXIT_CRITICAL(&s_network_lock);
                xSemaphoreGive(s_tts_mutex);
                speaking = false;
                channel_generation = transport_generation;
                pending &= ~(STARTUP_VOICE_WAKE | STARTUP_VOICE_DRAINED);
            }
            if (connected && !channel_ready)
            {
                const esp_xiaozhi_chat_audio_t params = {
                    .format = "opus", .sample_rate = 16000, .channels = 1, .frame_duration = 60,
                };
                esp_err_t error = esp_xiaozhi_chat_open_audio_channel(handle, &params, NULL, 0);
                portENTER_CRITICAL(&s_network_lock);
                bool current = s_chat_connected && s_transport_generation == channel_generation;
                portEXIT_CRITICAL(&s_network_lock);
                if (error != ESP_OK || !current || !startup_network_is_current(generation))
                {
                    ESP_LOGW(TAG, "Audio hello failed; refreshing session: %s", esp_err_to_name(error));
                    startup_chat_release(&handle);
                    channel_ready = false;
                    xEventGroupWaitBits(s_events, STARTUP_STOP_REQUESTED | STARTUP_NETWORK_CHANGED | STARTUP_AUDIO_CHANGED,
                                        pdFALSE, pdFALSE, pdMS_TO_TICKS(3000));
                    continue;
                }
                xSemaphoreTake(s_media_mutex, portMAX_DELAY);
                xSemaphoreTake(s_video_mutex, portMAX_DELAY);
                s_media_handle = handle;
                xSemaphoreGive(s_video_mutex);
                xSemaphoreGive(s_media_mutex);
                channel_ready = true;
                portENTER_CRITICAL(&s_network_lock);
                s_audio_transport_ready = s_network_ready && s_chat_connected &&
                                          s_transport_generation == channel_generation;
                portEXIT_CRITICAL(&s_network_lock);
                ESP_LOGI(TAG, "Audio channel ready; TLS/hello complete, enabling local capture/playback");
                xEventGroupSetBits(s_events, STARTUP_AUDIO_CONTROL);
                xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
                portENTER_CRITICAL(&s_network_lock);
                speaking = startup_state_is_locked(DESK_DEVICE_SPEAKING);
                portEXIT_CRITICAL(&s_network_lock);
                startup_protocol_voice_mode(speaking ? DESK_VOICE_SPEAKING : DESK_VOICE_WAKE_STANDBY);
                xSemaphoreGive(s_tts_mutex);
                desk_companion_voice_memory_log("audio_channel_ready");
            }
            portENTER_CRITICAL(&s_network_lock);
            int monitor_command = s_monitor_command;
            s_monitor_command = 0;
            monitor_running = startup_state_is_locked(DESK_DEVICE_MONITORING) || startup_state_is_locked(DESK_DEVICE_MONITOR_STARTING);
            bool monitor_allowed = startup_state_is_locked(DESK_DEVICE_MONITOR_STARTING) &&
                                   startup_state_context_locked().ready && !s_monitor_live;
            portEXIT_CRITICAL(&s_network_lock);
            if (monitor_command == 2 || (monitor_running && (pending & STARTUP_MONITOR_ERROR)))
            {
                startup_monitor_end(handle, monitor_command == 2 ? NULL : "相机或音频传输失败");
                shown_state = -1;
                continue;
            }
            if (monitor_command == 1 || monitor_command == 3)
            {
                bool allowed = monitor_command == 1 && channel_ready && s_camera_ready && monitor_allowed;
                if (allowed)
                {
                    xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
                    desk_companion_voice_set_mode(DESK_VOICE_PAUSED);
                    xSemaphoreGive(s_tts_mutex);
                    /* 先完成第二条 TLS 握手，再启用相机 DMA，降低内部内存峰值。 */
                    xSemaphoreTake(s_video_mutex, portMAX_DELAY);
                    esp_err_t video_error = esp_xiaozhi_chat_start_monitor_video(handle);
                    xSemaphoreGive(s_video_mutex);
                    desk_companion_status_t status = video_error == ESP_OK ?
                        desk_camera_monitor_start(startup_monitor_frame, startup_monitor_event) : DESK_COMPANION_STATUS_IO;
                    if (status != DESK_COMPANION_STATUS_OK)
                    {
                        xSemaphoreTake(s_video_mutex, portMAX_DELAY);
                        esp_xiaozhi_chat_stop_monitor_video(handle);
                        xSemaphoreGive(s_video_mutex);
                        ESP_LOGW(TAG, "Monitor video start failed: transport=%s, camera=%d",
                                 esp_err_to_name(video_error), (int)status);
                    }
                    portENTER_CRITICAL(&s_network_lock);
                    s_monitor_live = status == DESK_COMPANION_STATUS_OK;
                    allowed = s_monitor_live && startup_state_is_locked(DESK_DEVICE_MONITOR_STARTING);
                    portEXIT_CRITICAL(&s_network_lock);
                    if (!allowed && status == DESK_COMPANION_STATUS_OK)
                    {
                        startup_monitor_end(handle, "设备状态已变化");
                    }
                }
                if (!allowed)
                {
                    portENTER_CRITICAL(&s_network_lock);
                    if (monitor_command == 1)
                    {
                        startup_state_dispatch_locked(DESK_DEVICE_EVENT_MONITOR_STOP);
                        if (!s_monitor_live)
                        {
                            startup_state_dispatch_locked(DESK_DEVICE_EVENT_MONITOR_STOPPED);
                        }
                    }
                    portEXIT_CRITICAL(&s_network_lock);
                    if (voice_ready)
                    {
                        xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
                        startup_protocol_voice_mode(DESK_VOICE_WAKE_STANDBY);
                        xSemaphoreGive(s_tts_mutex);
                    }
                    esp_xiaozhi_chat_send_monitor_message(handle, "busy", "设备正在播放或采集音频，或相机不可用");
                }
                else
                {
                    startup_show_status("Camera capturing...", NULL);
                    shown_state = DESK_DEVICE_MONITOR_STARTING;
                }
                continue;
            }
            if (monitor_running && (pending & STARTUP_MONITOR_READY))
            {
                xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
                portENTER_CRITICAL(&s_network_lock);
                bool accept = startup_state_dispatch_locked(DESK_DEVICE_EVENT_MONITOR_READY);
                portEXIT_CRITICAL(&s_network_lock);
                if (accept)
                {
                    uint32_t playback_generation = desk_companion_voice_begin_playback();
                    portENTER_CRITICAL(&s_network_lock);
                    s_monitor_playback_generation = playback_generation;
                    portEXIT_CRITICAL(&s_network_lock);
                    desk_companion_voice_set_mode(DESK_VOICE_MONITOR);
                }
                xSemaphoreGive(s_tts_mutex);
                if (!accept)
                {
                    startup_monitor_end(handle, "设备状态已变化");
                    continue;
                }
                esp_xiaozhi_chat_send_monitor_message(handle, "ready", NULL);
                ESP_LOGI(TAG, "Monitor ready: separate video WSS and duplex Opus audio WSS");
                desk_companion_voice_memory_log("monitor_ready");
                continue;
            }
            if (monitor_running)
            {
                xEventGroupWaitBits(s_events, STARTUP_WAKE_EVENTS, pdFALSE, pdFALSE,
                                    pdMS_TO_TICKS(1000));
                continue;
            }
            /* 会话建立不依赖本地音频；先完成握手，再等待音频任务的 ready 通知。 */
            if (!voice_ready)
            {
                startup_show_status(channel_ready ? "Preparing audio..." : "Connecting to Xiaozhi", NULL);
                xEventGroupWaitBits(s_events, STARTUP_WAKE_EVENTS, pdFALSE, pdFALSE,
                                    monitor_cleanup ? pdMS_TO_TICKS(1000) : idle_wait);
                continue;
            }
            if (pending & STARTUP_VOICE_DRAINED)
            {
                portENTER_CRITICAL(&s_network_lock);
                /* 上一个回答的排空通知不能结束已经开始的新回答。 */
                if (s_drained_generation == s_tts_generation)
                {
                    startup_state_dispatch_locked(DESK_DEVICE_EVENT_TTS_DRAINED);
                }
                speaking = startup_state_is_locked(DESK_DEVICE_SPEAKING);
                portEXIT_CRITICAL(&s_network_lock);
                conversation_deadline = xTaskGetTickCount() + pdMS_TO_TICKS(CONFIG_DESK_COMPANION_VOICE_IDLE_SECONDS * 1000);
                ESP_LOGI(TAG, "TTS playback drained");
            }
            if (channel_ready && (pending & STARTUP_VOICE_WAKE) &&
                desk_companion_xiaozhi_app_get_state() == DESK_DEVICE_WAKING)
            {

                conversation_deadline = xTaskGetTickCount() + pdMS_TO_TICKS(CONFIG_DESK_COMPANION_VOICE_IDLE_SECONDS * 1000);
                portENTER_CRITICAL(&s_network_lock);
                bool interrupted = s_wake_interrupted;
                s_wake_interrupted = false;
                portEXIT_CRITICAL(&s_network_lock);
                xSemaphoreTake(s_media_mutex, portMAX_DELAY);
                esp_err_t error = interrupted ? esp_xiaozhi_chat_send_abort_speaking(handle,
                    ESP_XIAOZHI_CHAT_ABORT_SPEAKING_REASON_WAKE_WORD_DETECTED) : ESP_OK;
                if (error == ESP_OK) error = esp_xiaozhi_chat_send_wake_word(handle, "你好小智");
                xSemaphoreGive(s_media_mutex);
                if (error != ESP_OK) pending |= STARTUP_VOICE_ERROR;
                speaking = false;
                ESP_LOGI(TAG, "%s", interrupted ? "Playback interrupted by wake word; listening again" : "Conversation awakened");
            }
            if ((pending & STARTUP_VOICE_ERROR) ||
                (startup_conversation_active() && !speaking && (int32_t)(xTaskGetTickCount() - conversation_deadline) >= 0))
            {
                xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
                portENTER_CRITICAL(&s_network_lock);
                startup_state_dispatch_locked(DESK_DEVICE_EVENT_DIALOGUE_END);
                s_receiving_tts = false;
                if (!startup_state_is_locked(DESK_DEVICE_RINGING))
                {
                    s_wake_interrupted = false;
                }
                portEXIT_CRITICAL(&s_network_lock);
                startup_protocol_voice_mode(DESK_VOICE_PAUSED);
                startup_protocol_voice_flush();
                xSemaphoreGive(s_tts_mutex);
                /* 先等最后一次上传退出，再发送停止，避免尾包落在 listen:stop 之后。 */
                xSemaphoreTake(s_media_mutex, portMAX_DELAY);
                if (channel_ready)
                {
                    esp_xiaozhi_chat_send_stop_listening(handle);
                    esp_xiaozhi_chat_send_abort_speaking(handle, ESP_XIAOZHI_CHAT_ABORT_SPEAKING_REASON_STOP_LISTENING);
                }
                xSemaphoreGive(s_media_mutex);
                speaking = false;
                ESP_LOGI(TAG, "Conversation ended; returning to wake standby");
            }
            portENTER_CRITICAL(&s_network_lock);
            bool listening = startup_state_is_locked(DESK_DEVICE_LISTENING);
            speaking = startup_state_is_locked(DESK_DEVICE_SPEAKING);
            bool wake_pending = desk_device_fsm_wake_pending(&s_device);
            portEXIT_CRITICAL(&s_network_lock);
            if (channel_ready && startup_conversation_active() && !speaking && !listening &&
                (!wake_pending || (pending & STARTUP_VOICE_WAKE)))
            {
                esp_err_t error = esp_xiaozhi_chat_send_start_listening(handle, ESP_XIAOZHI_CHAT_LISTENING_MODE_AUTO);
                if (error == ESP_OK)
                {
                    xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
                    portENTER_CRITICAL(&s_network_lock);
                    listening = startup_state_dispatch_locked(DESK_DEVICE_EVENT_LISTEN);
                    portEXIT_CRITICAL(&s_network_lock);
                    if (listening) startup_protocol_voice_mode(DESK_VOICE_LISTENING);
                    xSemaphoreGive(s_tts_mutex);
                    ESP_LOGI(TAG, "Listening: Opus 16k/mono/60ms, server VAD auto-stop");
                }
                else
                {
                    startup_voice_event(DESK_VOICE_ERROR, 0);
                }
            }
            else if (channel_ready && !startup_conversation_active() && !speaking && !wake_pending)
            {
                xSemaphoreTake(s_tts_mutex, portMAX_DELAY);
                startup_protocol_voice_mode(DESK_VOICE_WAKE_STANDBY);
                xSemaphoreGive(s_tts_mutex);
            }
            if (startup_ota_validate(&handle))
            {
                channel_ready = false;
                shown_state = -1;
                continue;
            }
            if (!s_ota_validation_pending && !boot_result_shown)
            {
                portENTER_CRITICAL(&s_network_lock);
                bool voice_started = s_voice_ready;
                portEXIT_CRITICAL(&s_network_lock);
                if (voice_started)
                {
                    desk_ota_report_result();
                    desk_ota_ui_boot_result(&s_graphics);
                    boot_result_shown = true;
                }
            }
            if (startup_ota_run(&handle, generation))
            {
                channel_ready = false;
                shown_state = -1;
                continue;
            }
            int state = desk_companion_xiaozhi_app_get_state();
            if (state != shown_state)
            {
                startup_show_status(state == DESK_DEVICE_IDLE ? "Ready\nSay Ni Hao Xiao Zhi" :
                                    state == DESK_DEVICE_WAKING ? "Wake detected\nPreparing to listen" :
                                    state == DESK_DEVICE_LISTENING ? "Listening\nSpeak naturally" :
                                    state == DESK_DEVICE_THINKING ? "Thinking\nWaiting for reply" :
                                    state == DESK_DEVICE_SPEAKING ? "Xiaozhi speaking" :
                                    state == DESK_DEVICE_RESUMING ? "Preparing to listen" :
                                    state == DESK_DEVICE_MONITOR_STOPPING ? "Stopping camera..." : "Connecting to Xiaozhi", NULL);
                shown_state = state;
            }
            startup_expression_update();
            /* 图形任务实际应用后再回执；接收回调不发送 MQTT，避免通道锁重入。 */
            portENTER_CRITICAL(&s_network_lock);
            uint32_t expression_revision = s_expression_applied_revision;
            bool expression_ack = expression_revision != 0 &&
                                  expression_revision != s_expression_acked_revision;
            portEXIT_CRITICAL(&s_network_lock);
            if (expression_ack && esp_xiaozhi_chat_send_expression_ack(handle, expression_revision) == ESP_OK)
            {
                portENTER_CRITICAL(&s_network_lock);
                s_expression_acked_revision = expression_revision;
                portEXIT_CRITICAL(&s_network_lock);
                ESP_LOGI(TAG, "Web expression config applied: revision=%lu", (unsigned long)expression_revision);
            }
            xEventGroupWaitBits(s_events, STARTUP_WAKE_EVENTS, pdFALSE, pdFALSE, pdMS_TO_TICKS(1000));
            continue;
        }
        if (displayed_generation != generation)
        {
            startup_show_network_status(true);
            displayed_generation = generation;
        }
        esp_err_t error = startup_chat_start(generation, &handle);
        if (!startup_network_is_current(generation))
        {
            startup_chat_release(&handle);
            continue;
        }
        if (error == ESP_OK)
        {
            session_generation = generation;
            channel_ready = false;
            shown_state = -1;
            /* 回到状态检查，已启动会话只等待联网变化，不重复创建实例。 */
            continue;
        }
        xEventGroupWaitBits(s_events, STARTUP_WAKE_EVENTS, pdFALSE, pdFALSE,
            pdMS_TO_TICKS(CONFIG_DESK_COMPANION_XIAOZHI_RETRY_INTERVAL_MS));
    }
}


desk_companion_status_t desk_companion_xiaozhi_app_start(
    const graphics_port_t *graphics, desk_companion_reprovision_callback_t reprovision)
{
    if (s_task != NULL || s_events != NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    portENTER_CRITICAL(&s_network_lock);
    s_network_ready = false;
    s_network_generation = 0;
    s_chat_connected = false;
    s_audio_transport_ready = false;
    desk_device_fsm_init(&s_device);
    s_receiving_tts = false;
    s_wake_interrupted = false;
    s_goodbye = false;
    s_voice_ready = false;
    strcpy(s_chat_emotion, "neutral");
    s_expression_wake_generation = 0;
    s_expression_config = (desk_expression_config_t)DESK_EXPRESSION_CONFIG_DEFAULT;
    s_expression_applied_revision = s_expression_acked_revision = 0;
    s_audio_enabled = true;
    s_audio_stopping = false;
    s_monitor_live = false;
    s_monitor_command = 0;
    s_monitor_playback_generation = 0;
    s_reprovision_requested = false;
    s_reprovision = reprovision;
    s_qr_payload[0] = '\0';
    portEXIT_CRITICAL(&s_network_lock);
    s_graphics = graphics != NULL ? *graphics : (graphics_port_t){0};
    s_camera_ready = false;
    s_volume_label = NULL;
    if (s_graphics.lock != NULL && s_graphics.lock(1000))
    {
        s_screen = lv_obj_create(NULL);
        lv_obj_set_style_bg_color(s_screen, lv_color_white(), 0);
        lv_obj_set_style_text_color(s_screen, lv_color_black(), 0);
        lv_screen_load(s_screen);
        desk_companion_status_t expression_status = desk_expression_init(s_screen);
        if (expression_status != DESK_COMPANION_STATUS_OK)
        {
            ESP_LOGW(TAG, "Expression resources unavailable: status=%d; keeping home screen", expression_status);
        }
        s_graphics.unlock();
    }
    else
    {
        s_graphics = (graphics_port_t){0};
        ESP_LOGW(TAG, "Display unavailable; use serial QR fallback URL");
    }
    s_events = xEventGroupCreate();
    if (s_events == NULL)
    {
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    s_ota_available = false;
    s_ota_validation_pending = desk_ota_boot_pending();
    s_ota_validation_network_seen = false;
    s_ota_validation_voice_seen = false;
    s_ota_validation_deadline = desk_ota_now_ms() + CONFIG_DESK_COMPANION_OTA_BOOT_WIFI_TIMEOUT_SECONDS * 1000U;
    s_ota_failures = 0;
    s_ota_retry_at = desk_ota_now_ms();
    s_ota_offers = xQueueCreate(1, sizeof(desk_ota_manifest_t));
    if (s_ota_offers == NULL)
    {
        vEventGroupDelete(s_events);
        s_events = NULL;
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    s_media_mutex = xSemaphoreCreateMutex();
    s_video_mutex = xSemaphoreCreateMutex();
    s_tts_mutex = xSemaphoreCreateMutex();
    if (s_media_mutex == NULL || s_video_mutex == NULL || s_tts_mutex == NULL)
    {
        if (s_media_mutex != NULL) vSemaphoreDelete(s_media_mutex);
        if (s_video_mutex != NULL) vSemaphoreDelete(s_video_mutex);
        if (s_tts_mutex != NULL) vSemaphoreDelete(s_tts_mutex);
        s_media_mutex = s_video_mutex = s_tts_mutex = NULL;
        vEventGroupDelete(s_events);
        s_events = NULL;
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    portENTER_CRITICAL(&s_network_lock);
    startup_state_dispatch_locked(DESK_DEVICE_EVENT_START);
    portEXIT_CRITICAL(&s_network_lock);
    if (s_graphics.lock != NULL)
    {
        desk_companion_status_t status = desk_camera_preview_start(&s_graphics, startup_camera_event);
        s_camera_ready = status == DESK_COMPANION_STATUS_OK;
        if (!s_camera_ready)
        {
            ESP_LOGW(TAG, "Camera preview service unavailable: status=%d", (int)status);
        }
    }
    desk_companion_status_t reminder_status = desk_reminder_start(startup_reminder_notify);
    if (reminder_status != DESK_COMPANION_STATUS_OK ||
        xTaskCreate(startup_ring_task, "reminder_ring", 4096, NULL, 4, &s_ring_task) != pdPASS)
    {
        desk_companion_status_t cleanup = desk_companion_xiaozhi_app_stop();
        return cleanup == DESK_COMPANION_STATUS_OK ? DESK_COMPANION_STATUS_NO_MEMORY : cleanup;
    }
    esp_err_t error = esp_event_handler_instance_register(ESP_XIAOZHI_CHAT_EVENTS,
        ESP_EVENT_ANY_ID, startup_chat_event, NULL, &s_chat_event_handler);
    if (error != ESP_OK)
    {
        desk_companion_status_t cleanup = desk_companion_xiaozhi_app_stop();
        return cleanup == DESK_COMPANION_STATUS_OK ? DESK_COMPANION_STATUS_IO : cleanup;
    }
    if (xTaskCreate(startup_audio_task, "audio_control", 4096, NULL, 4, &s_audio_task) != pdPASS)
    {
        desk_companion_status_t cleanup = desk_companion_xiaozhi_app_stop();
        return cleanup == DESK_COMPANION_STATUS_OK ? DESK_COMPANION_STATUS_NO_MEMORY : cleanup;
    }
    if (xTaskCreate(startup_task, "xiaozhi_startup", STARTUP_TASK_STACK_SIZE,
                    NULL, 4, &s_task) == pdPASS)
    {
        if (desk_ota_check_task_create(startup_ota_check_worker, NULL, &s_ota_check_task))
        {
            return DESK_COMPANION_STATUS_OK;
        }
    }
    desk_companion_status_t cleanup = desk_companion_xiaozhi_app_stop();
    return cleanup == DESK_COMPANION_STATUS_OK ? DESK_COMPANION_STATUS_NO_MEMORY : cleanup;
}

desk_companion_status_t desk_companion_xiaozhi_app_stop(void)
{
    if (s_events == NULL)
    {
        return DESK_COMPANION_STATUS_OK;
    }
    portENTER_CRITICAL(&s_network_lock);
    startup_state_dispatch_locked(DESK_DEVICE_EVENT_STOP);
    portEXIT_CRITICAL(&s_network_lock);
    xEventGroupSetBits(s_events, STARTUP_STOP_REQUESTED);
    if (s_ota_check_task != NULL)
    {
        EventBits_t bits = xEventGroupWaitBits(s_events, STARTUP_OTA_CHECK_STOPPED,
                                              pdFALSE, pdFALSE, pdMS_TO_TICKS(20000));
        if (!(bits & STARTUP_OTA_CHECK_STOPPED))
        {
            return DESK_COMPANION_STATUS_TIMEOUT;
        }
        desk_ota_check_task_delete(s_ota_check_task);
        s_ota_check_task = NULL;
    }
    if (s_task != NULL)
    {
        xEventGroupSetBits(s_events, STARTUP_STOP_REQUESTED);
        EventBits_t bits = xEventGroupWaitBits(s_events, STARTUP_STOPPED,
            pdFALSE, pdTRUE, pdMS_TO_TICKS(45000));
        if (!(bits & STARTUP_STOPPED))
        {
            return DESK_COMPANION_STATUS_TIMEOUT;
        }
        s_task = NULL;
    }
    if (s_audio_task != NULL)
    {
        EventBits_t bits = xEventGroupWaitBits(s_events, STARTUP_AUDIO_STOPPED,
            pdFALSE, pdTRUE, pdMS_TO_TICKS(20000));
        if (!(bits & STARTUP_AUDIO_STOPPED))
        {
            return DESK_COMPANION_STATUS_TIMEOUT;
        }
        vTaskDelete(s_audio_task);
        s_audio_task = NULL;
    }
    if (s_chat_event_handler != NULL)
    {
        esp_event_handler_instance_unregister(ESP_XIAOZHI_CHAT_EVENTS,
            ESP_EVENT_ANY_ID, s_chat_event_handler);
        s_chat_event_handler = NULL;
    }
    if (s_ring_task != NULL)
    {
        xEventGroupSetBits(s_events, STARTUP_RING_SHUTDOWN);
        EventBits_t bits = xEventGroupWaitBits(s_events, STARTUP_RING_STOPPED,
            pdFALSE, pdTRUE, pdMS_TO_TICKS(10000));
        if (!(bits & STARTUP_RING_STOPPED)) return DESK_COMPANION_STATUS_TIMEOUT;
        vTaskDelete(s_ring_task);
        s_ring_task = NULL;
    }
    desk_companion_status_t reminder_status = desk_reminder_stop();
    if (reminder_status != DESK_COMPANION_STATUS_OK) return reminder_status;
    desk_companion_status_t camera_status = desk_camera_preview_stop();
    if (camera_status != DESK_COMPANION_STATUS_OK)
    {
        return camera_status;
    }
    s_camera_ready = false;
    portENTER_CRITICAL(&s_network_lock);
    s_voice_ready = false;
    portEXIT_CRITICAL(&s_network_lock);
    desk_companion_status_t voice_status = desk_companion_voice_stop();
    if (voice_status != DESK_COMPANION_STATUS_OK)
    {
        return voice_status;
    }
    if (s_graphics.lock != NULL && s_graphics.lock(1000))
    {
        desk_expression_deinit();
        lv_obj_clean(s_screen); /* 移除按钮回调，随后才能释放事件组。 */
        s_volume_label = NULL;
        s_graphics.unlock();
    }
    else if (s_graphics.lock != NULL)
    {
        /* 图形线程可能仍在执行按钮回调，保留锁和事件组供调用方重试。 */
        return DESK_COMPANION_STATUS_TIMEOUT;
    }
    vSemaphoreDelete(s_media_mutex);
    s_media_mutex = NULL;
    vSemaphoreDelete(s_video_mutex);
    s_video_mutex = NULL;
    vSemaphoreDelete(s_tts_mutex);
    s_tts_mutex = NULL;
    portENTER_CRITICAL(&s_network_lock);
    startup_state_dispatch_locked(DESK_DEVICE_EVENT_STOPPED);
    portEXIT_CRITICAL(&s_network_lock);
    if (s_ota_offers != NULL)
    {
        vQueueDelete(s_ota_offers);
        s_ota_offers = NULL;
    }
    vEventGroupDelete(s_events);
    s_events = NULL;
    return DESK_COMPANION_STATUS_OK;
}
