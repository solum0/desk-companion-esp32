# ESP32-C3 MCP / MQTT 灯控固件

基于 ESP-IDF 5.5.5，支持 BLE 扫码配网、Wi-Fi 自动重连、MQTT 5.0、WS2812 和本地 MCP HTTP。

## 接入小智语音灯控

C3 连接你自己的 MQTT Broker。网关通过 MQTT 调用灯控业务，本地 `/mcp` 也能调用同一灯控业务。绑定、注册和消息格式见 [灯控配置](../../docs/mqtt_light_control_2026-10-12.md)。

生成配置时使用你自己的设备 MAC、Broker 地址和独立输出目录：

```sh
python tools/prepare_device_config.py --mac 02:00:00:00:00:02 --idf "$IDF_PATH" --uri mqtts://gateway.example.invalid:8884 --out ../private-light-config
```

替换示例中的 MAC 和地址。脚本生成 `device-config.bin` 和含连接凭据的注册记录。`device_cfg` 分区的地址是 `0x1f0000`，大小为 `0x10000`。绑定码与连接凭据应存放在仓库外。BLE 手机配网可独立使用。

## 构建与烧录

在已激活 ESP-IDF 5.5.5 的终端进入本目录：

```sh
idf.py set-target esp32c3
idf.py build
idf.py -p PORT flash monitor
```

将 `PORT` 换成设备串口。应用镜像位于 `build/blink.bin`。分区表为 2 MiB Flash、单工厂应用分区，普通烧录保留专用配置分区。

## BLE 扫码配网

1. 首次启动或没有保存 Wi-Fi 时，设备广播 `PROV_XXXXXX` BLE 服务。
2. 串口输出 `BLE provisioning QR URL:` 以及一整行网址：

   ```text
   https://espressif.github.io/esp-jumpstart/qrcode.html?data=%7B...
   ```

3. 复制**完整网址**到电脑浏览器，网页显示二维码。
4. 手机安装 Espressif 的 **ESP BLE Prov** 应用，开启蓝牙并授予应用所需权限，在应用内扫描电脑上的二维码。
5. 选择设备可连接的 Wi-Fi，输入密码，等待成功。当前 ESP32-C3 使用 2.4 GHz Wi-Fi。
6. 串口出现 `Connected, IP ...`；随后输出 MCP 地址和访问凭据。

该网址用于显示二维码，BLE 凭据交换由手机应用完成。普通浏览器打开网址本身不会向 ESP32 写入 Wi-Fi。

二维码载荷格式：

```json
{"ver":"v1","name":"PROV_XXXXXX","pop":"设备独立校验码","transport":"ble"}
```

设备使用 Security 1（X25519 + AES-CTR + PoP）。校验码首次生成后保存在 `prov_identity/pop`；网址已对 JSON 进行 URL 编码。网址包含配网校验码，应作为设备配网凭据保管。

Wi-Fi 凭据由 ESP-IDF 保存在 NVS。成功后自动停止 BLE 配网并释放蓝牙内存，之后重启直接联网，不重复进入配网。断线后每 5 秒尝试重连；配网期间的连接和重试由配网管理器负责，错误凭据可在同一次配网过程中重新提交。

需要换网络时，应用可调用 `project_wifi_reset_credentials()` 清除 Wi-Fi 凭据并重启，保留二维码身份和 MCP token。该接口没有暴露给 AI 工具。当前没有实体复位按键/串口命令。开发阶段也可执行以下命令重新配网，但会同时清除设备 PoP、MCP token 和整个 Flash：

```powershell
idf.py -p PORT erase-flash
idf.py -p PORT flash monitor
```

手机应用与官方说明：[Android 应用](https://github.com/espressif/esp-idf-provisioning-android)、[iOS 应用](https://github.com/espressif/esp-idf-provisioning-ios)、[ESP-IDF 配网文档](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32c3/api-reference/provisioning/wifi_provisioning.html)。

## WS2812

在 `Component config → WS2812 component` 配置：

| 配置 | 当前值 | 用途 |
| --- | --- | --- |
| `PROJECT_WS2812_GPIO` | 8 | 数据引脚，按实际板卡修改 |
| `PROJECT_WS2812_COUNT` | 1 | 灯珠数量，1～256 |
| `PROJECT_WS2812_USE_RMT` | 开启 | RMT；关闭时使用 SPI2 |

采用 GRB WS2812 时序，底层依赖 `espressif/led_strip` 2.5.5。亮度与颜色分别保存，输出按 `color × brightness / 255` 缩放。多任务写入由互斥锁串行化。

`Application configuration` 控制开机是否闪烁和默认周期。默认每 1000 ms 切换一次灯光，颜色 `(16,16,16)`；收到 `set_led` 命令后停止闪烁并应用颜色，避免闪烁任务覆盖远程命令。关闭闪烁时保留当前亮灭状态。

## MCP 控制

联网后默认启动局域网 MCP 服务：

```text
MCP URL: http://设备IP:8080/mcp
MCP Authorization: Bearer 设备token
```

token 首次生成后保存在 `mcp_identity/token`，重启继续使用。把地址及 `Authorization` 请求头填入支持自定义请求头的 MCP 客户端。设备提供本地固定 Bearer 鉴权，未实现 OAuth 自动发现；面向公网的接入需要另配 TLS/认证网关。

支持 MCP `2025-06-18` 和 `2025-03-26`，使用 Streamable HTTP 的无会话 JSON 响应模式：

- `POST /mcp`：`initialize`、`ping`、`tools/list`、`tools/call`。
- 通知返回 HTTP 202；`GET` 和 `DELETE` 返回 405，不开启 SSE 流。
- 后续请求携带协商版本的 `MCP-Protocol-Version`。
- 所有 POST 携带 `Content-Type: application/json` 和 `Accept: application/json, text/event-stream`。
- 单条消息最多 2048 字节，JSON 嵌套最多 16 层，每秒最多 10 次已鉴权 POST。
- 默认拒绝带 `Origin` 的浏览器请求；可在 `PROJECT_MCP_ALLOWED_ORIGIN` 配置一个精确匹配的 Origin。原生 MCP 客户端通常不发送此头。

| 工具 | 参数 | 行为 |
| --- | --- | --- |
| `get_status` | `{}` | 查询 Wi-Fi、灯光目标状态、闪烁和最近硬件错误 |
| `set_led` | 至少一个 `on/red/green/blue/brightness` | 设置整条灯带并停止闪烁；省略 `on` 时点亮 |
| `set_blink` | 必填 `enabled`，可选 `period_ms` | 开关闪烁；周期范围 50～3600000 ms |

颜色和亮度范围均为整数 0～255。拒绝未知字段、重复参数键、类型不匹配及越界值；工具执行失败返回 `isError:true`。状态是目标值，实际输出失败时 `hardware_status` 为非零项目错误码。

PowerShell 请求示例（替换 IP 和 token）：

```powershell
$headers = @{
    Authorization = 'Bearer 串口显示的token'
    Accept = 'application/json, text/event-stream'
    'MCP-Protocol-Version' = '2025-06-18'
}
$url = 'http://设备IP:8080/mcp'
$initialize = '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"local-test","version":"1.0"}}}'
Invoke-RestMethod -Uri $url -Method Post -Headers $headers -ContentType 'application/json' -Body $initialize
$notification = '{"jsonrpc":"2.0","method":"notifications/initialized"}'
Invoke-RestMethod -Uri $url -Method Post -Headers $headers -ContentType 'application/json' -Body $notification
$command = '{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"set_led","arguments":{"red":255,"green":0,"blue":0,"brightness":32}}}'
Invoke-RestMethod -Uri $url -Method Post -Headers $headers -ContentType 'application/json' -Body $command
```

协议参考：[MCP HTTP 传输](https://modelcontextprotocol.io/specification/2025-06-18/basic/transports)、[MCP tools](https://modelcontextprotocol.io/specification/2025-06-18/server/tools)。

## 后续配置 MQTT 5.0

当前 `PROJECT_MQTT_URI=""`，USB 独立配置分区优先提供 URI、用户名和密码。没有独立配置时才使用 menuconfig 默认值；两者都为空时日志显示 `Broker not configured; MQTT disabled`。主题前缀仍由 `Component config → MQTT 5.0 component` 配置。

支持 `mqtt://` 和 `mqtts://`；TLS 使用 ESP-IDF CA 证书包验证服务器，不跳过证书校验。客户端强制使用 `MQTT_PROTOCOL_V_5`，Broker 需支持 MQTT 5.0。

客户端名为 `light_<完整MAC>`，默认主题：

```text
esp32/light/light_<MAC>/set           接收控制命令（QoS 1）
esp32/light/light_<MAC>/state         返回命令结果（QoS 1）
esp32/light/light_<MAC>/availability  保留 online/offline，遗嘱为 offline
```

命令直接使用与 MCP 一致的工具名和参数对象：

```json
{"name":"set_led","arguments":{"on":true,"red":0,"green":255,"blue":0,"brightness":32}}
```

订阅使用 MQTT 5 属性，不回放已有 retained 命令；也拒绝实时收到的 retained 控制消息。接收端拼接分片并检查偏移/长度，命令上限 1024 字节，回复使用非阻塞发送队列。断开后由 ESP-MQTT 自动重连。QoS 1 可能重复投递，本工程灯光设置命令可以重复执行。

参考：[ESP-MQTT 文档](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32c3/api-reference/protocols/mqtt.html)。

## 组件与职责

| 目录 | 职责 |
| --- | --- |
| `main/app/blink_app.c` | Composition root：初始化顺序和绑定 |
| `main/service/device_service.*` | 灯光业务状态、严格参数验证、共享工具接口 |
| `components/project_common` | 项目错误码、工具回调契约、受限 JSON 解析 |
| `components/project_provisioning` | BLE 配网、二维码网址、设备 PoP 身份 |
| `components/project_wifi` | Wi-Fi 生命周期、连接状态、重连、凭据复位 |
| `components/project_mqtt5` | MQTT 5.0 传输及命令分片 |
| `components/project_ws2812` | BSP 灯带接口和 ESP-IDF 私有适配 |
| `components/project_mcp` | 可独立测试的 MCP 协议与 HTTP port |

App 使用服务/BSP 公共接口；MCP、MQTT 不直接操作灯珠，通过 `project_tool_callback_t` 向应用分发。公开接口采用标准 C 类型与 `project_status_t`，ESP-IDF 类型留在 `port/`。业务服务使用 FreeRTOS 的任务/同步接口，没有宣称 RTOS 可移植性。

网络服务的 ESP-IDF 调用只在 port 中；WS2812 的私有 BSP port 因 led_strip 框架需要直接绑定 RMT/SPI，作为有记录的 Vendor 框架例外。无无效占位层。

原来的 `main/platform/`、`main/impl/` 和 `blink_service.*` 保留为历史源码，不参与当前构建；当前所有灯光写入由新组件负责。

## 验证

主机测试编译**真实** MCP、JSON 和灯光业务 C 源码，替换 FreeRTOS 调度与硬件写入，不模拟手机/Broker：

```sh
python tests/run_host_tests.py --cc gcc --idf "$IDF_PATH"
```

检查初始化版本协商、工具发现、字符串 id、非法 JSON/批请求/深层消息、重复字段、非法参数、无 id 通知不写硬件、颜色停止闪烁和硬件错误返回。

上板验证顺序：首次 BLE 扫码配网 → 重启自动联网 → MCP 查询/设置颜色/闪烁 → 后续配置 Broker 并验证 MQTT 5.0 连接、控制和掉线重连。
