#ifndef DESK_COMPANION_XIAOZHI_IDENTITY_H
#define DESK_COMPANION_XIAOZHI_IDENTITY_H

#include "Desk_Companion_status.h"

/** NVS 初始化后、首次调用小智 SDK 前执行；保留已有 Client-Id。 */
desk_companion_status_t desk_companion_xiaozhi_identity_init(void);

#endif
