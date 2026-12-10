#include "private/desk_companion_expression.h"
#include "desk_companion_expression_assets_port.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "desk_expression";
static lv_obj_t *s_panel;
static lv_obj_t *s_home;
static lv_obj_t *s_image;
static lv_obj_t *s_label;
static lv_image_dsc_t s_descriptor;
static desk_expression_model_t s_model;
static const void *s_assets;
static size_t s_asset_size;
static desk_device_state_t s_shown_state = DESK_DEVICE_STATE_COUNT;
static char s_shown_emotion[DESK_EXPRESSION_NAME_SIZE];

static void expression_restore_home(void)
{
    if (s_panel != NULL && lv_screen_active() == s_panel)
    {
        lv_screen_load(s_home);
    }
}

void desk_expression_hide(void)
{
    desk_expression_model_dismiss(&s_model);
    expression_restore_home();
}

static void expression_touched(lv_event_t *event)
{
    /* 退出手势只用于返回，松手前不向主界面按钮继续投递触摸事件。 */
    lv_indev_wait_release(lv_event_get_indev(event));
    desk_expression_hide();
    ESP_LOGI(TAG, "Screen touched: home restored; expression waits for 15 s idle without touch");
}

desk_companion_status_t desk_expression_init(lv_obj_t *home)
{
    if (home == NULL || s_panel != NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    desk_companion_status_t status = desk_expression_assets_open(&s_assets, &s_asset_size);
    if (status != DESK_COMPANION_STATUS_OK ||
        desk_expression_find_asset(s_assets, s_asset_size, "neutral") == NULL)
    {
        if (status == DESK_COMPANION_STATUS_OK)
        {
            desk_expression_assets_close();
        }
        s_assets = NULL;
        s_asset_size = 0;
        return status == DESK_COMPANION_STATUS_OK ? DESK_COMPANION_STATUS_IO : status;
    }
    s_home = home;
    s_model = (desk_expression_model_t){0};
    s_shown_state = DESK_DEVICE_STATE_COUNT;
    s_shown_emotion[0] = '\0';
    s_panel = lv_obj_create(NULL);
    /* 与主界面共用同一 display，自动继承其旋转与触摸方向。 */
    lv_obj_remove_flag(s_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(s_panel, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(s_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_panel, 0, 0);
    lv_obj_set_style_border_width(s_panel, 0, 0);
    lv_obj_add_event_cb(s_panel, expression_touched, LV_EVENT_PRESSED, NULL);
    s_image = lv_image_create(s_panel);
    lv_obj_remove_flag(s_image, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(s_image, LV_ALIGN_CENTER, 0, -12);
    s_label = lv_label_create(s_panel);
    lv_obj_remove_flag(s_label, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_text_color(s_label, lv_color_black(), 0);
    lv_obj_align(s_label, LV_ALIGN_BOTTOM_MID, 0, -24);
    ESP_LOGI(TAG, "128 px Noto expression page ready; auto show after 15 s idle without touch");
    return DESK_COMPANION_STATUS_OK;
}

void desk_expression_update(desk_device_state_t state, bool ready, uint32_t wake_generation,
                            const char *emotion)
{
    if (s_panel == NULL)
    {
        return;
    }
    lv_display_t *display = lv_obj_get_display(s_home);
    lv_obj_t *active = lv_display_get_screen_active(display);
    bool page_available = active == s_home || active == s_panel;
    bool idle_waiting = s_model.idle_waiting;
    bool show = desk_expression_should_show(&s_model, state, ready, page_available,
                                            lv_tick_get(), lv_display_get_inactive_time(display));
    if (!idle_waiting && s_model.idle_waiting)
    {
        ESP_LOGI(TAG, "Idle expression countdown started: 15 s without touch");
    }
    if (!show)
    {
        expression_restore_home();
        return;
    }
    const char *name = desk_expression_for_state(state, emotion);
    const void *bitmap = desk_expression_find_asset(s_assets, s_asset_size, name);
    if (bitmap == NULL)
    {
        desk_expression_hide();
        return;
    }
    if (s_shown_state != state || strcmp(s_shown_emotion, name) != 0)
    {
        lv_image_cache_drop(&s_descriptor);
        s_descriptor = (lv_image_dsc_t){
            .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565A8,
                       .w = DESK_EXPRESSION_SIZE, .h = DESK_EXPRESSION_SIZE,
                       .stride = DESK_EXPRESSION_SIZE * 2},
            .data_size = DESK_EXPRESSION_SIZE * DESK_EXPRESSION_SIZE * 3,
            .data = bitmap,
        };
        lv_image_set_src(s_image, &s_descriptor);
        lv_obj_invalidate(s_image);
        lv_label_set_text(s_label, desk_expression_phase(state));
        s_shown_state = state;
        strcpy(s_shown_emotion, name);
        ESP_LOGI(TAG, "Expression: phase=%s emotion=%s", desk_expression_phase(state), name);
    }
    if (lv_screen_active() != s_panel)
    {
        lv_screen_load(s_panel);
        ESP_LOGI(TAG, "Fullscreen expression shown after idle timeout: wake=%lu", (unsigned long)wake_generation);
    }
}

void desk_expression_deinit(void)
{
    if (s_panel != NULL)
    {
        desk_expression_hide();
        lv_obj_delete(s_panel);
        s_panel = NULL;
        s_home = s_image = s_label = NULL;
        lv_image_cache_drop(&s_descriptor);
        s_descriptor = (lv_image_dsc_t){0};
    }
    /* 控件和图像缓存释放后，才允许撤销 Flash 映射。 */
    if (s_assets != NULL)
    {
        desk_expression_assets_close();
    }
    s_assets = NULL;
    s_asset_size = 0;
}
