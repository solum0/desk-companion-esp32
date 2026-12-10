#include "desk_companion_ota_ui.h"
#include "private/desk_companion_reminder_font.h"
#include "desk_companion_diagnostics_port.h"
#include "Desk_Companion_graphics_esp32.h"
#include <stdio.h>
#include <stdlib.h>

#ifndef DESK_SELF_TEST_SCREEN_CAPTURE
#define DESK_SELF_TEST_SCREEN_CAPTURE 0
#endif

static graphics_port_t s_graphics;
static lv_obj_t *s_page, *s_previous, *s_title, *s_bar, *s_value;
#if DESK_SELF_TEST_SCREEN_CAPTURE
static bool s_capture_done;

static void ota_ui_capture(const char *kind)
{
    if (s_capture_done)
    {
        return;
    }
    desk_diagnostics_delay_ms(300);
    if (!s_graphics.lock(1000))
    {
        return;
    }
    size_t count;
    uint16_t *pixels = graphics_esp32_capture_finish(&count);
    s_graphics.unlock();
    s_capture_done = true;
    if (pixels != NULL)
    {
        printf("OTA_SCREEN_BEGIN 320 240 %s\n", kind);
        const char digits[] = "0123456789abcdef";
        const uint8_t *bytes = (const uint8_t *)pixels;
        for (size_t offset = 0; offset < count * 2; offset += 128)
        {
            char line[257];
            size_t length = count * 2 - offset;
            if (length > 128)
            {
                length = 128;
            }
            for (size_t index = 0; index < length; ++index)
            {
                line[index * 2] = digits[bytes[offset + index] >> 4];
                line[index * 2 + 1] = digits[bytes[offset + index] & 15];
            }
            line[length * 2] = 0;
            printf("OTA_SCREEN_DATA %u %s\n", (unsigned)offset, line);
        }
        puts("OTA_SCREEN_END");
        free(pixels);
    }
}
#endif

bool desk_ota_ui_open(const graphics_port_t *graphics)
{
    if (s_page != NULL || graphics == NULL || graphics->lock == NULL || graphics->unlock == NULL)
    {
        return false;
    }
    s_graphics = *graphics;
    if (!s_graphics.lock(1000))
    {
        return false;
    }
    s_previous = lv_screen_active();
    s_page = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_page, lv_color_white(), 0);
    lv_obj_set_style_text_font(s_page, &desk_reminder_font, 0);
    s_title = lv_label_create(s_page);
    lv_label_set_text(s_title, "Updating firmware");
    lv_obj_align(s_title, LV_ALIGN_TOP_MID, 0, 48);
    s_bar = lv_bar_create(s_page);
    lv_obj_set_size(s_bar, 240, 12);
    lv_obj_align(s_bar, LV_ALIGN_CENTER, 0, 0);
    s_value = lv_label_create(s_page);
    lv_obj_set_width(s_value, 280);
    lv_obj_set_style_text_align(s_value, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(s_value, "0%");
    lv_obj_align(s_value, LV_ALIGN_TOP_MID, 0, 144);
    lv_screen_load(s_page);
#if DESK_SELF_TEST_SCREEN_CAPTURE
    s_capture_done = false;
    graphics_esp32_capture_start();
#endif
    s_graphics.unlock();
    return true;
}

void desk_ota_ui_progress(desk_ota_progress_stage_t stage, unsigned percent, void *context)
{
    (void)context;
    if (s_page == NULL || !s_graphics.lock(1000))
    {
        return;
    }
    lv_label_set_text(s_title, stage == DESK_OTA_PROGRESS_VERIFY ? "Verifying firmware" :
                      stage == DESK_OTA_PROGRESS_REBOOT ? "Restarting" : "Updating firmware");
    lv_bar_set_value(s_bar, percent <= 100 ? (int)percent : 100, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_value, "%u%%", percent);
    s_graphics.unlock();
#if DESK_SELF_TEST_SCREEN_CAPTURE
    if (stage == DESK_OTA_PROGRESS_DOWNLOAD && percent == 50)
    {
        ota_ui_capture("PROGRESS");
    }
#endif
}

void desk_ota_ui_error(const char *reason)
{
    if (s_page != NULL && s_graphics.lock(1000))
    {
        lv_label_set_text(s_title, "OTA failed");
        lv_label_set_text(s_value, reason != NULL ? reason : "Download error");
        lv_obj_set_style_text_color(s_value, lv_color_hex(0xc62828), 0);
        lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
        s_graphics.unlock();
    }
}

void desk_ota_ui_close(void)
{
    if (s_page != NULL && s_graphics.lock(1000))
    {
#if DESK_SELF_TEST_SCREEN_CAPTURE
        size_t count;
        free(graphics_esp32_capture_finish(&count));
#endif
        lv_screen_load(s_previous);
        lv_obj_delete(s_page);
        s_page = NULL;
        s_graphics.unlock();
    }
}

void desk_ota_ui_boot_result(const graphics_port_t *graphics)
{
    desk_ota_record_t record;
    desk_ota_boot_record(&record);
    if (record.presented || (record.phase != DESK_OTA_SUCCESS && record.phase != DESK_OTA_ROLLED_BACK &&
                            record.phase != DESK_OTA_FAILED))
    {
        return;
    }
    if (!desk_ota_ui_open(graphics))
    {
        return;
    }
    if (s_graphics.lock(1000))
    {
        lv_label_set_text(s_title, record.phase == DESK_OTA_SUCCESS ? "OTA success" :
                          record.phase == DESK_OTA_ROLLED_BACK ? "OTA rolled back" : "OTA failed");
        lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_value, record.phase == DESK_OTA_SUCCESS ? record.target : record.reason);
        s_graphics.unlock();
#if DESK_SELF_TEST_SCREEN_CAPTURE
        ota_ui_capture(record.phase == DESK_OTA_SUCCESS ? "SUCCESS" :
                       record.phase == DESK_OTA_ROLLED_BACK ? "ROLLBACK" : "FAILURE");
#endif
        desk_diagnostics_delay_ms(record.phase == DESK_OTA_SUCCESS ? 5000 : 8000);
        desk_ota_result_presented();
    }
    desk_ota_ui_close();
}
