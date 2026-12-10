#ifndef DESK_COMPANION_CAMERA_IMAGE_H
#define DESK_COMPANION_CAMERA_IMAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DESK_CAMERA_IMAGE_WIDTH 320
#define DESK_CAMERA_IMAGE_HEIGHT 240
#define DESK_CAMERA_IMAGE_BYTES (DESK_CAMERA_IMAGE_WIDTH * DESK_CAMERA_IMAGE_HEIGHT * 2)
#define DESK_CAMERA_SOURCE_WIDTH 240
#define DESK_CAMERA_SOURCE_HEIGHT 320

/* OV3660 240x320 全帧顺时针旋转 90 度，配合显示器逆时针旋转，转为 LVGL 小端 RGB565。 */
bool desk_camera_image_convert(const uint8_t *source, size_t length,
                               uint16_t width, uint16_t height, uint8_t *destination);

#endif
