#include "desk_companion_self_test_ui.h"
#include "desk_companion_self_test.h"
#include "private/desk_companion_expression_model.h"
#include "private/desk_companion_reminder_font.h"
#include "desk_companion_expression_assets_port.h"
#include "Desk_Companion_st7789p3.h"
#include "Desk_Companion_graphics_esp32.h"

#include <stdio.h>
#include <stdlib.h>
#include "esp_log.h"
#include "sdkconfig.h"
#include "noto_emoji.h"

static const char *TAG = "desk_self_test";

#ifndef DESK_SELF_TEST_SCREEN_CAPTURE
#define DESK_SELF_TEST_SCREEN_CAPTURE 0
#endif
#ifndef DESK_SELF_TEST_CAMERA_FAILURE_DEMO
#define DESK_SELF_TEST_CAMERA_FAILURE_DEMO 0
#endif
static graphics_port_t s_graphics;
static lv_obj_t *s_page, *s_title, *s_bar, *s_codes;
static char s_last_errors[128];

const char *desk_self_test_last_errors(void)
{
    return s_last_errors;
}

static desk_companion_status_t self_test_check(desk_diagnostic_item_t item, char *detail, size_t capacity)
{
#if CONFIG_DESK_COMPANION_SELF_TEST_INJECT_CAMERA_FAILURE || DESK_SELF_TEST_CAMERA_FAILURE_DEMO
    if (item == DESK_DIAGNOSTIC_CAMERA)
    {
        snprintf(detail, capacity, "[模拟故障] OV3660 未检测到");
        return DESK_COMPANION_STATUS_NOT_FOUND;
    }
#endif
    if (item == DESK_DIAGNOSTIC_EXPRESSION)
    {
        const void *data = NULL;
        size_t size = 0;
        desk_companion_status_t status = desk_expression_assets_open(&data, &size);
        bool opened = status == DESK_COMPANION_STATUS_OK;
        for (size_t index = 0; status == DESK_COMPANION_STATUS_OK && index < noto_emoji_symbol_count; ++index)
        {
            if (desk_expression_find_asset(data, size, noto_emoji_symbols[index].name) == NULL)
            {
                status = DESK_COMPANION_STATUS_IO;
            }
        }
        if (opened)
        {
            desk_expression_assets_close();
        }
        snprintf(detail, capacity, status == DESK_COMPANION_STATUS_OK ?
                 "21 种表情资源格式及边界有效" : "表情分区缺失或资源格式不兼容");
        return status;
    }
    return desk_diagnostics_check(item, detail, capacity);
}

static void self_test_progress(const desk_self_test_report_t *report,
                                desk_diagnostic_item_t current, void *context)
{
    (void)context;
    if (current < DESK_DIAGNOSTIC_COUNT)
    {
        const desk_self_test_result_t *result = &report->items[current];
        ESP_LOGI(TAG, "item=%u state=%u attempts=%u status=%d detail=%s", (unsigned)current,
                 (unsigned)result->state, result->attempts, result->status, result->detail);
    }
    else
    {
        ESP_LOGI(TAG, "SELF_TEST_RESULT %s completed=%u failed=%u safe_to_resume=%d",
                 report->failed == 0 ? "PASS" : "FAIL", report->completed, report->failed,
                 desk_diagnostics_can_resume());
    }
    char codes[64] = {0};
    if (report->finished && report->failed != 0)
    {
        desk_self_test_error_text(report, s_last_errors, sizeof(s_last_errors));
        desk_self_test_error_codes(report, codes, sizeof(codes));
        ESP_LOGW(TAG, "SELF_TEST_CODES %s", codes);
    }
    /* 成功直接进入正常界面；失败只显示简短英文，详细原因留在日志。 */
    if (report->finished && report->failed == 0)
    {
        return;
    }
    if (s_page == NULL || !s_graphics.lock(1000))
    {
        return;
    }
    if (report->finished)
    {
        char errors[128];
        desk_self_test_error_text(report, errors, sizeof(errors));
        lv_label_set_text(s_title, "Self-test failed");
        lv_obj_align(s_title, LV_ALIGN_TOP_MID, 0, 32);
        lv_label_set_text(s_codes, errors);
        lv_obj_set_style_text_color(s_codes, lv_color_hex(0xc62828), 0);
        lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
    }
    else
    {
        lv_bar_set_value(s_bar, report->completed * 100 / DESK_DIAGNOSTIC_COUNT, LV_ANIM_OFF);
    }
    s_graphics.unlock();
}

desk_companion_status_t desk_self_test_boot(const graphics_port_t *graphics)
{
    s_last_errors[0] = '\0';
    s_graphics = graphics != NULL ? *graphics : (graphics_port_t){0};
    lv_obj_t *previous = NULL;
    if (s_graphics.lock != NULL && s_graphics.unlock != NULL && s_graphics.lock(1000))
    {
        previous = lv_screen_active();
        s_page = lv_obj_create(NULL);
        lv_obj_set_style_bg_color(s_page, lv_color_white(), 0);
        lv_obj_set_style_text_font(s_page, &desk_reminder_font, 0);
        s_title = lv_label_create(s_page);
        lv_label_set_text(s_title, "开机自检");
        lv_obj_align(s_title, LV_ALIGN_TOP_MID, 0, 64);
        s_bar = lv_bar_create(s_page);
        lv_obj_set_size(s_bar, 240, 10);
        lv_obj_align(s_bar, LV_ALIGN_CENTER, 0, 10);
        s_codes = lv_label_create(s_page);
        lv_obj_set_width(s_codes, 280);
        lv_obj_set_style_text_align(s_codes, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_text(s_codes, "");
        lv_obj_align(s_codes, LV_ALIGN_TOP_MID, 0, 72);
#if DESK_SELF_TEST_SCREEN_CAPTURE
        graphics_esp32_capture_start();
#endif
        lv_screen_load(s_page);
        s_graphics.unlock();
        st7789p3_backlight_on();
    }
    ESP_LOGI(TAG, "SELF_TEST_BEGIN mode=%s; diagnostic hardware exclusively reserved",
#if CONFIG_DESK_COMPANION_SELF_TEST_INJECT_CAMERA_FAILURE || DESK_SELF_TEST_CAMERA_FAILURE_DEMO
             "SIMULATED_CAMERA_FAILURE"
#else
             "HARDWARE"
#endif
    );
    const desk_self_test_ops_t ops = {
        .check = self_test_check, .now_ms = desk_diagnostics_now_ms,
        .delay_ms = desk_diagnostics_delay_ms, .can_resume = desk_diagnostics_can_resume,
    };
    desk_self_test_report_t report;
    desk_companion_status_t status = desk_self_test_run(&report, &ops, self_test_progress, NULL);
#if DESK_SELF_TEST_SCREEN_CAPTURE
    desk_diagnostics_delay_ms(300);
    if (s_page != NULL && s_graphics.lock(1000))
    {
        size_t pixels;
        uint16_t *snapshot = graphics_esp32_capture_finish(&pixels);
        s_graphics.unlock();
        if (snapshot != NULL && report.failed != 0)
        {
            printf("SELF_TEST_SCREEN_BEGIN 320 240 %s\n", report.failed == 0 ? "PASS" : "FAIL");
            const uint8_t *bytes = (const uint8_t *)snapshot;
            const char hex[] = "0123456789abcdef";
            for (size_t offset = 0; offset < pixels * 2; offset += 128)
            {
                char line[257];
                size_t length = pixels * 2 - offset;
                if (length > 128)
                {
                    length = 128;
                }
                for (size_t index = 0; index < length; ++index)
                {
                    line[index * 2] = hex[bytes[offset + index] >> 4];
                    line[index * 2 + 1] = hex[bytes[offset + index] & 15];
                }
                line[length * 2] = '\0';
                printf("SELF_TEST_SCREEN_DATA %u %s\n", (unsigned)offset, line);
            }
            puts("SELF_TEST_SCREEN_END");
            free(snapshot);
        }
        else
        {
            free(snapshot);
        }
    }
#endif
    if (!desk_diagnostics_can_resume())
    {
        /* 诊断任务仍持有硬件时保留失败页面，不能清屏后启动业务。 */
        return status;
    }
    if (report.failed != 0)
    {
        desk_diagnostics_delay_ms(15000);
    }
    if (s_page != NULL && s_graphics.lock(1000))
    {
        lv_screen_load(previous);
        lv_obj_delete(s_page);
        s_page = NULL;
        s_graphics.unlock();
    }
    return status;
}
