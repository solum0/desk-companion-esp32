# 小智语音控制 ESP32-C3 WS2812

小智语音后端调用 `self.lights.set_power` 或 `self.lights.get_status`。网关把调用转成 MQTT 5.0 命令，并等待 C3 返回带同一请求 ID 的回执。ESP32-C3 本地也提供 MCP HTTP，语音控灯使用 MQTT 链路。

## 配置与绑定

1. 构建并烧录 [ESP32-C3 灯控固件](../firmware/esp32c3_mcp_light/)。默认控制 GPIO 8 上的一颗 WS2812。
2. 从 C3 工程运行 `tools/prepare_device_config.py`，填写真实设备 MAC、自有 MQTT 地址和源码树之外的输出目录。可选 `--wifi` 导入本机的私有 Wi-Fi JSON。
3. 将生成的 `device-config.bin` 写入 C3 的 `device_cfg` 分区（地址 `0x1f0000`，大小 `0x10000`）。普通应用烧录保留该分区。
4. 由网关管理员在可信网络中通过 `POST /internal/lights/register` 导入本机私有的 `light-registration.json`。之后登录智控台，在 `/music-library/lights.html` 用设备 MAC 和绑定码完成绑定。
5. 语音唤醒后说“开灯”或“关灯”。如果绑定了多盏灯，可以指定绑定名称。

## 消息示例

以下 MAC 为本地管理的示例地址。设备以 `light_020000000002` 作为 Client ID 和用户名，密码由配置工具为每台设备单独生成。

```text
esp32/light/light_020000000002/set
esp32/light/light_020000000002/state
esp32/light/light_020000000002/availability
```

开灯请求为 `{"id":"example-request","name":"set_led","arguments":{"on":true}}`。网关只在收到硬件成功回执后返回成功。为避免翻转后执行过期命令，灯光控制请求不使用 MQTT retain。
