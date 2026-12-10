#ifndef DESK_COMPANION_SELF_TEST_UI_H
#define DESK_COMPANION_SELF_TEST_UI_H

#include "Desk_Companion_graphics_port.h"
#include "Desk_Companion_status.h"

/* 启动任务同步执行独立诊断，结束后释放页面和诊断占用，再启动业务。 */
desk_companion_status_t desk_self_test_boot(const graphics_port_t *graphics);
const char *desk_self_test_last_errors(void);

#endif
