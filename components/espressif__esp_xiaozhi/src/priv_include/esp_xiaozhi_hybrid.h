#pragma once

#include "esp_xiaozhi_transport.h"

/* SDK 私有移植端：双通道生命周期及跨 MQTT/WSS 的消息顺序。 */
typedef uint32_t esp_xiaozhi_hybrid_handle_t;
esp_err_t esp_xiaozhi_hybrid_start(esp_xiaozhi_hybrid_handle_t *handle,
                                  esp_xiaozhi_transport_handle_t owner,
                                  const esp_xiaozhi_transport_callbacks_t *callbacks);
void esp_xiaozhi_hybrid_stop(esp_xiaozhi_hybrid_handle_t handle);
esp_err_t esp_xiaozhi_hybrid_send_text(esp_xiaozhi_hybrid_handle_t handle, const char *text);
esp_err_t esp_xiaozhi_hybrid_send_binary(esp_xiaozhi_hybrid_handle_t handle,
                                       const uint8_t *data, size_t size);
esp_err_t esp_xiaozhi_hybrid_start_video(esp_xiaozhi_hybrid_handle_t handle);
void esp_xiaozhi_hybrid_stop_video(esp_xiaozhi_hybrid_handle_t handle);
esp_err_t esp_xiaozhi_hybrid_send_video(esp_xiaozhi_hybrid_handle_t handle,
                                       const uint8_t *data, size_t size);
