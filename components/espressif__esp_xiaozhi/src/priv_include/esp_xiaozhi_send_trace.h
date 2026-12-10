#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* 私有 SDK 诊断：lock 为混合协议锁，send 为持锁后的封装与 WebSocket 调用。 */
void esp_xiaozhi_send_trace_hybrid(const uint8_t *data, size_t length,
                                  uint32_t lock_us, uint32_t send_us, bool error);
