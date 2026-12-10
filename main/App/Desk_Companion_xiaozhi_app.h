#ifndef DESK_COMPANION_XIAOZHI_APP_H
#define DESK_COMPANION_XIAOZHI_APP_H

#include <stdbool.h>
#include "Desk_Companion_status.h"
#include "Desk_Companion_graphics_port.h"
#include "desk_companion_device_state.h"

/* App 仅发起业务请求，由 composition root 绑定平台配网实现。 */
typedef desk_companion_status_t (*desk_companion_reprovision_callback_t)(void);

/** 启动联网后获取配置、首次激活及会话生命周期任务。graphics 可为空。 */
desk_companion_status_t desk_companion_xiaozhi_app_start(
    const graphics_port_t *graphics, desk_companion_reprovision_callback_t reprovision);

/** 由 composition root 绑定网络通知，字符串会立即复制，不阻塞事件线程。 */
void desk_companion_xiaozhi_app_network_changed(bool ready, const char *qr_payload, void *context);

/** 请求任务清理会话后退出，调用前先停止网络回调来源。 */
desk_companion_status_t desk_companion_xiaozhi_app_stop(void);

/** 非阻塞读取当前业务状态；普通待机模式下资源尚未就绪时返回 CONNECTING。 */
desk_device_state_t desk_companion_xiaozhi_app_get_state(void);

#endif
