#ifndef DESK_COMPANION_EXPRESSION_H
#define DESK_COMPANION_EXPRESSION_H

#include "desk_companion_expression_model.h"
#include "Desk_Companion_status.h"
#include "lvgl.h"

/* App 私有 LVGL 接口；所有调用都持图形锁，网络回调不直接操作控件。 */
desk_companion_status_t desk_expression_init(lv_obj_t *home);
void desk_expression_update(desk_device_state_t state, bool ready, uint32_t wake_generation,
                            const char *emotion);
void desk_expression_hide(void);
void desk_expression_deinit(void);

#endif
