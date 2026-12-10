/* GNU Unifont 17.0.04 字形子集，授权及源地址见 main/assets/UNIFONT-LICENSE.txt。 */
#include "private/desk_companion_reminder_font.h"

extern const uint8_t reminder_cjk_start[] asm("_binary_reminder_cjk_bin_start");

static bool reminder_glyph_descriptor(const lv_font_t *font, lv_font_glyph_dsc_t *glyph,
                                      uint32_t code, uint32_t next)
{
    (void)next;
    uint32_t index;
    if (code >= 0x3000 && code <= 0x303f)
    {
        index = code - 0x3000;
    }
    else if (code >= 0x4e00 && code <= 0x9fff)
    {
        index = 64 + code - 0x4e00;
    }
    else if (code >= 0xff00 && code <= 0xffef)
    {
        index = 64 + 20992 + code - 0xff00;
    }
    else
    {
        return false;
    }
    *glyph = (lv_font_glyph_dsc_t){.resolved_font = font, .adv_w = 16, .box_w = 16,
        .box_h = 16, .format = LV_FONT_GLYPH_FORMAT_A1, .gid.index = index};
    return true;
}

static const void *reminder_glyph_bitmap(lv_font_glyph_dsc_t *glyph, lv_draw_buf_t *buffer)
{
    if (glyph == NULL || buffer == NULL || buffer->data == NULL ||
        glyph->gid.index >= 64 + 20992 + 240 || buffer->header.w < 16 ||
        buffer->header.h < 16 || buffer->header.stride < 16 ||
        buffer->header.stride > buffer->data_size / 16)
    {
        return NULL;
    }
    /* LVGL 9 的位图回调返回 draw buffer，软件渲染器读取 A8 遮罩。
       Flash 中保留 1 bit 字形，逐字展开到 LVGL 提供的临时缓冲。 */
    const uint8_t *source = reminder_cjk_start + glyph->gid.index * 32;
    for (uint32_t row = 0; row < 16; ++row)
    {
        uint8_t *destination = buffer->data + row * buffer->header.stride;
        for (uint32_t column = 0; column < 16; ++column)
        {
            destination[column] = (source[row * 2 + column / 8] & (0x80 >> (column % 8))) ? 255 : 0;
        }
    }
    return buffer;
}

const lv_font_t desk_reminder_font = {
    .get_glyph_dsc = reminder_glyph_descriptor,
    .get_glyph_bitmap = reminder_glyph_bitmap,
    .line_height = 18,
    .base_line = 0,
    .fallback = LV_FONT_DEFAULT,
};
