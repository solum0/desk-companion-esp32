#ifndef DESK_COMPANION_NETWORK_H
#define DESK_COMPANION_NETWORK_H

#include <stdbool.h>
#include "Desk_Companion_status.h"

/* Core 平台网络能力；由 composition root 绑定，不暴露 IDF 类型。 */
/* qr_payload 非空时仅在回调期间有效，调用方需复制后异步绘制。 */
typedef void (*desk_companion_network_callback_t)(bool ready, const char *qr_payload, void *context);

/** 初始化 NVS、网络栈、事件循环并预分配 Wi-Fi；先于显示/语音调用，不启动连接。 */
desk_companion_status_t desk_companion_network_init(void);

/** 无凭据或开机连接失败达上限时扫码配网；获取 IP 并关闭 BLE 后通知 ready，回调不得阻塞。 */
desk_companion_status_t desk_companion_network_start(
    desk_companion_network_callback_t callback, void *context);

/** 释放 STA、事件及重连定时器。生命周期接口由启动任务串行调用。 */
desk_companion_status_t desk_companion_network_stop(void);

/** 已获取 IP 且 BLE 配网已结束。 */
bool desk_companion_network_is_ready(void);

/** App 已确认空闲并释放音频/会话后调用；备份旧凭据并重新打开 BLE 配网。 */
desk_companion_status_t desk_companion_network_reprovision(void);

#endif
