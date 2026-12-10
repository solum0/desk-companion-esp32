#pragma once
#include <stdatomic.h>
#include "Desk_Companion_ov3660.h"

#define DESK_CAMERA_FRAME_POOL_SLOTS 3

typedef struct
{
    uint8_t *data;
    size_t capacity;
    atomic_bool borrowed;
} desk_camera_frame_slot_t;

typedef struct
{
    desk_camera_frame_slot_t slots[DESK_CAMERA_FRAME_POOL_SLOTS];
} desk_camera_frame_pool_t;

/* 调用者提供连续内存；初始化/释放只能在所有消费者停止时执行。 */
void desk_camera_frame_pool_init(desk_camera_frame_pool_t *pool, uint8_t *memory, size_t slot_capacity);
bool desk_camera_frame_pool_copy(desk_camera_frame_pool_t *pool, const ov3660_frame_t *source,
                                 ov3660_frame_t *target);
bool desk_camera_frame_pool_release(desk_camera_frame_pool_t *pool, ov3660_frame_t *frame);
