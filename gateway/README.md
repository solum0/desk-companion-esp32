# 小智 MQTT + WebSocket 通信网关

设备与网关之间：MQTT over TLS 承载全部 JSON 消息，音频 WSS 承载双向 Opus；
开启监控时并行建立独立视频 WSS，停止监控后释放。
网关与现有小智语音服务之间：复用普通 WebSocket v1，不修改 ASR、LLM、TTS、MCP 业务实现。
设备对话路径不创建 UDP socket。现有 WebSocket、MQTT + UDP 模式保留，通过 OTA 显式选择。

设计参考 [78/xiaozhi-mqtt-gateway](https://github.com/78/xiaozhi-mqtt-gateway)、
[小智 WebSocket 协议](https://github.com/78/xiaozhi-esp32/blob/main/docs/websocket.md)
和 [服务端 MQTT 网关集成说明](https://github.com/xinnan-tech/xiaozhi-esp32-server/blob/main/docs/mqtt-gateway-integration.md)。
参考桥接结构，代码为本工程新增实现；不沿用开源网关的 UDP 音频及固定测试 token。

## 自托管部署

独立的 Docker Compose 项目提供网关、EMQX Broker 和设备侧 TLS 入口。先部署 [上游小智服务器](https://github.com/xinnan-tech/xiaozhi-esp32-server)，并让网关加入可访问 OTA、语音和管理 API 的 Docker 网络。上游 OTA 需下发 WebSocket 配置。

在 `gateway/` 目录执行：

```sh
python3 init_env.py
cat .env.example >> .env
cp nginx.conf nginx.local.conf
mkdir -p releases expression-settings
sudo chown 10001:10001 releases expression-settings
```

编辑 `.env`，填写实际的公网域名、Docker 网络和上游服务地址。在 `nginx.local.conf` 中替换示例域名及 TLS 证书路径。网页默认走管理站点的 HTTPS 入口，设备入口默认使用 TCP 9443 和 8884。通过网页写入表情时，将同一份 `expression-settings/` 目录提供给上游语音扩展。

```sh
docker compose config --quiet
docker compose up -d --build
docker compose exec -T tls nginx -t
docker compose exec -T gateway python -c "import urllib.request; print(urllib.request.urlopen('http://127.0.0.1:8080/health').status)"
```

`init_env.py` 首次生成独立服务密钥，SQLite 数据卷保存设备凭据。证书更新后可运行 `docker compose exec -T tls nginx -s reload`。

## 固件接入

在 S3 的 `menuconfig → Xiaozhi Assistant → Default OTA URL` 中设置自有地址，例如 `https://gateway.example.invalid:9443/xiaozhi/hybrid/ota/`。继续使用同一后端的既有设备可通过普通烧录保留 NVS 中的身份和 Wi-Fi 配置。

OTA 在已有服务器响应上追加 `transport_mode: "mqtt_websocket"`，同时下发：

- `mqtt`：TLS endpoint、短期用户名/密码、独立发布/订阅/遗嘱主题。
- `websocket`：WSS 音频地址、同一个短期随机票据、协议版本 1。

激活响应原样转发，不给尚未激活的设备签发网关凭据。票据默认有效期 24 小时；
过期或任一通道故障后，App 清理旧会话并重新取 OTA 配置。
MQTT 权限限制到本票据的发布/订阅主题，禁止跨设备订阅和 retain 消息。
Broker 使用内部 HTTP 鉴权/授权接口，接口不经公网 TLS 入口发布。

## 混合协议 v1

WSS 建立后，网关发送 8 字节二进制连接标记：`XZ00` + 大端 `uint32 epoch`。
这里的标记是音频通道协议元数据，不承载应用消息。应用 hello、监听、打断、TTS 状态、
识别文本、MCP 等始终走 MQTT。

每个方向的 JSON 与音频共享连续序号，均从 1 开始：

- MQTT JSON 增加 `hybrid_epoch`、`hybrid_seq`，其余字段沿用小智协议。
- WSS 音频为 `XZ01` + 大端 `uint32 epoch` + 大端 `uint32 seq` + 原始 Opus 帧。
- 网关转发到原后端时去掉新增字段/头；下行再补上连接代号和序号。
- 固件等待 MQTT SUBACK、WSS 连接与连接标记全部完成后，才报告连接就绪并发送 hello。

这样，TTS start/stop 和音频按原后端的顺序交给固件；麦克风音频也不会超越 MQTT listen。
MQTT 使用 QoS 1，重复序号不重复执行。旧 epoch 数据丢弃。
重排最多缓存 64 项；固件 10 秒无排序进展、网关待补序号超时或队列溢出时关闭会话，
不无限等待，也不跳过缺失消息后继续播放。WSS 重建生成新 epoch。

设备音频帧上限为 4084 字节（加头后 4096 字节）；当前 60 ms Opus 帧不改变编码方式。
生产默认最多 32 个音频会话，凭据存储最多 4096 条。此实现为单网关实例；
多实例需要共享凭据存储和会话路由，不能直接扩容多个副本。

## 独立监控视频 WSS

固件从 OTA 音频 URL 的固定 `/xiaozhi/hybrid/audio/` 后缀派生视频入口，
复用 TLS 主机、证书校验和设备票据，不需要清除 NVS 或改变 OTA 配置格式。
视频握手携带 `Authorization`、`Device-Id`、`Client-Id` 和 `Hybrid-Epoch`；
网关只允许当前音频会话且正在开启监控的设备连接，每个会话最多一条视频 WSS。
网关返回 `XZV0` + 大端 uint32 epoch，固件核对后才初始化相机。

视频直接发送 `MJF0` + 大端 uint32 frame_id + uint16 index + uint16 total + JPEG 分片，
每片数据最多 4000 字节，不再封装 `XZ01`，不消耗 MQTT/音频的统一序号。
监控麦克风 `MUA0` 和扬声器 `MDA0` 仍通过音频 WSS 的 `XZ01` 有序协议传输。
App 生命周期锁与 SDK 视频发送锁均独立于音频发送锁。
浏览器仍使用现有 `/monitor/api/ws` 接收完整 JPEG 和双向音频，无需更换网页。

网关用独立任务向网页发送 JPEG，只保留最新一张待发送帧，避免网页接收慢时
阻塞设备视频入口。网页持续 2 秒无法发送时关闭监控并通知设备停止，队列不无限增长。
固件视频发送允许 5 秒短暂背压，音频仍保持 1 秒上限；失败后保留断线清理，
不能在部分 WebSocket 帧已写出的连接上直接重发。排查及实测见
[视频发送超时修复记录](../docs/monitor_timeout_fix_2026-10-12.md)。

视频连接异常结束会停止本轮监控，音频会话继续保留；音频会话结束时视频一起关闭。
语音上游因空闲关闭时，正在运行的网页监控继续保留设备音视频连接；
监控结束后再关闭旧会话，让固件正常重连恢复 AI 对话。
停止、重新开启监控会释放旧视频连接、分片缓存和 PSRAM 工作区。视频不自动重连旧监控。
网关暂时兼容旧固件从音频入口发送 `MJF0`；新固件始终使用独立视频入口。
硬件验证及内存调整见 [双 WSS 实测记录](../docs/monitor_dual_wss_2026-10-12.md)。

## 验证与回退

本地网关逻辑测试：

```powershell
tmp\hybrid-gateway-venv\Scripts\python.exe -m unittest discover -s gateway\tests -v
```

隔离真实 Broker 集成测试在 Linux/Docker 执行，不映射宿主机端口、不使用真实设备绑定：

```sh
python3 init_env.py
docker compose --env-file .env -f tests/compose.yaml -p xiaozhi-hybrid-check up -d --build
docker compose --env-file .env -f tests/compose.yaml -p xiaozhi-hybrid-check exec -T gateway python /tests/e2e.py
docker compose --env-file .env -f tests/compose.yaml -p xiaozhi-hybrid-check down --volumes
```

固件排序主机测试执行实际 `esp_xiaozhi_hybrid.c`，模拟 RTOS 和网络接口，使用 CJSON 真正解析数据：

```sh
python3 gateway/tests/firmware_order_test.py \
  components/espressif__esp_xiaozhi/src/esp_xiaozhi_hybrid.c \
  managed_components/espressif__cjson/cJSON
```

若主机限制 LeakSanitizer 的线程检查，可对该测试设置 `ASAN_OPTIONS=detect_leaks=0`；
AddressSanitizer 和 UndefinedBehaviorSanitizer 仍检查非法访问和未定义行为。
该主机测试不替代板上双 TLS 连接的内存、实际麦克风、功放和连续对话测试。

回退：固件 OTA 地址恢复到原 `https://gateway.example.invalid/xiaozhi/ota/`，正常重新烧录；
原后端入口仍在。可停止新 Compose 项目，保留凭据数据卷；不执行其他项目的 `down`。

应用固件发布使用挂载到 `/releases` 的独立目录。`current.json` 默认关闭，必须指定
设备 MAC 范围、板型、芯片、资源版本、镜像大小及 SHA-256 才下发新版。查询接口
`GET /xiaozhi/hybrid/firmware/check` 不轮换 MQTT/WSS 凭据；原 OTA POST 同样可返回 manifest。
镜像按版本不可变，发布工具先校验并安装镜像，再原子切换目录清单。
操作及实机验证见 [OTA 下载与回滚](../docs/ota_download_rollback_2026-10-13.md)。
这些发布记录不写入 Java 管理页面的固件表，应使用项目发布工具管理。

设备结果使用 `POST /xiaozhi/hybrid/firmware/result`，要求设备已有票据并核对 MAC/Client-Id。
结果在私有凭据数据卷的 `ota_results` 表保存目标版本、运行版本、成功状态和简短原因，
按设备/报告 ID 幂等更新，最终回滚结果不会被迟到的失败重试覆盖。
新启动顺序与实机记录见 [OTA 后自检与结果上传](../docs/ota_wifi_voice_self_test_2026-10-13.md)。

网页上传、选择设备发布、撤回及结果查询已接入 `/firmware/api/`，复用智控台管理员会话。
固件目录因此需要对网关进程可写，下载与设备查询继续使用原接口；网页不会自动发布上传文件。
操作、部署与仅后端验证记录见 [网页固件管理](../docs/firmware_web_2026-10-13.md)。

智控台“表情管理”通过 `/expressions/api/config` 读取和保存管理员的全局表情配置。
挂载 `../voice/data/expression-settings:/emotion-data`，语音服务每轮回复重新读取策略。
支持此功能的固件在 hello 中声明 `expression_config=1`，配置和回执复用 MQTT 的统一序号；
离线设备下次 hello 补同步。网页收到设备应用回执才显示已确认，旧固件提示升级。
设备表情方向由 LVGL display 管理，网关不发送坐标或旋转；背景采用白色。
实现、部署和实机记录见 [网页表情管理](../docs/web_expression_management_2026-10-13.md)。
