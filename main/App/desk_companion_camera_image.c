#include "private/desk_companion_camera_image.h"

bool desk_camera_image_convert(const uint8_t *source, size_t length,
                               uint16_t width, uint16_t height, uint8_t *destination)
{
    if (source == NULL || destination == NULL ||
        width != DESK_CAMERA_SOURCE_WIDTH || height != DESK_CAMERA_SOURCE_HEIGHT ||
        length < (size_t)width * height * 2)
    {
        return false;
    }
    /* 16x16 分块使源帧与目标帧的局部数据都可在缓存内复用，避免整帧跨行读取
     * PSRAM。直接写后台帧，不申请暂存或 DMA 内存；字节访问兼容非对齐帧。
     * 240 和 320 均为 16 的倍数，像素映射与原顺时针旋转完全一致。 */
    const uint16_t tile_size = 16;
    const size_t source_stride = (size_t)width * 2;
    const size_t destination_stride = DESK_CAMERA_IMAGE_WIDTH * 2;
    for (uint16_t tile_y = 0; tile_y < height; tile_y += tile_size)
    {
        for (uint16_t tile_x = 0; tile_x < width; tile_x += tile_size)
        {
            for (uint16_t y = tile_y; y < tile_y + tile_size; ++y)
            {
                const uint8_t *source_pixel = source + (size_t)y * source_stride + tile_x * 2;
                size_t destination_offset = (size_t)tile_x * destination_stride + (height - 1 - y) * 2;
                for (uint16_t x = 0; x < tile_size; ++x)
                {
                    destination[destination_offset] = source_pixel[1];
                    destination[destination_offset + 1] = source_pixel[0];
                    source_pixel += 2;
                    destination_offset += destination_stride;
                }
            }
        }
    }
    return true;
}
