/* App 最新帧流水线的所有权管理；内存由平台分配，池内不保存原厂帧句柄。 */
#include "private/desk_companion_camera_frame_pool.h"
#include <string.h>

void desk_camera_frame_pool_init(desk_camera_frame_pool_t *pool, uint8_t *memory, size_t slot_capacity)
{
    for (unsigned index = 0; index < DESK_CAMERA_FRAME_POOL_SLOTS; ++index)
    {
        pool->slots[index].data = memory + index * slot_capacity;
        pool->slots[index].capacity = slot_capacity;
        atomic_init(&pool->slots[index].borrowed, false);
    }
}

bool desk_camera_frame_pool_copy(desk_camera_frame_pool_t *pool, const ov3660_frame_t *source,
                                 ov3660_frame_t *target)
{
    if (source == NULL || target == NULL || source->data == NULL || source->length == 0) return false;
    for (unsigned index = 0; index < DESK_CAMERA_FRAME_POOL_SLOTS; ++index)
    {
        desk_camera_frame_slot_t *slot = &pool->slots[index];
        bool available = false;
        if (source->length <= slot->capacity &&
            atomic_compare_exchange_strong(&slot->borrowed, &available, true))
        {
            memcpy(slot->data, source->data, source->length);
            *target = (ov3660_frame_t){.data = slot->data, .length = source->length,
                                      .width = source->width, .height = source->height};
            return true;
        }
    }
    return false;
}

bool desk_camera_frame_pool_release(desk_camera_frame_pool_t *pool, ov3660_frame_t *frame)
{
    if (frame == NULL || frame->data == NULL) return false;
    for (unsigned index = 0; index < DESK_CAMERA_FRAME_POOL_SLOTS; ++index)
    {
        if (frame->data == pool->slots[index].data)
        {
            /* 描述结构先失效，再交还槽；发送中的其他槽不受影响。 */
            memset(frame, 0, sizeof(*frame));
            atomic_store(&pool->slots[index].borrowed, false);
            return true;
        }
    }
    return false;
}
