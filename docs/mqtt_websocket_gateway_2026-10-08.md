# 2026-10-08 MQTT + WebSocket 网关验证记录

目标：设备的 JSON 消息走 MQTT over TLS，双向 Opus 音频走 WSS，由独立网关桥接到现有小智后端。

## 已完成

- 本地 `esp_xiaozhi` 组件新增 OTA 显式混合模式、双通道生命周期、上下行统一排序和故障刷新。
- 服务器 `/opt/xiaozhi/hybrid` 部署独立项目 `xiaozhi-hybrid`：gateway、broker、tls。
- 原管理与语音服务保留；原 OTA GET 返回 HTTP 200。
- `sdkconfig` 和 `sdkconfig.defaults` 的 OTA 均为
  `https://gateway.example.invalid:9443/xiaozhi/hybrid/ota/`。
- ESP-IDF 5.5.5 / ESP32-S3 编译和分区检查通过，应用分区剩余约 28%。
- 用户授权后，17:39 通过 <PORT> 完成 ESP32-S3 烧录，各镜像哈希校验通过；未擦除 NVS，
  原 Wi-Fi 配置与设备 UUID 保留。

## 验证证据

- 8 项网关逻辑测试通过：短期票据、过期、激活透传、配置转换、身份验证、主题 ACL、
  跨通道排序、重复消息、WSS 文本拒绝及重连 epoch。
- 4 项实际固件 C 排序函数主机测试通过：文本/音频乱序恢复、重复和旧 epoch 丢弃、
  缺序号超时清理、通道断线、初始化超时。AddressSanitizer 与 UndefinedBehaviorSanitizer 开启；
  该主机限制 LeakSanitizer 线程检查，因此单独关闭泄漏扫描。
- 隔离 Docker 网络中的真实 EMQX 集成通过：错误密码拒绝、hello MQTT 往返、
  音频 WSS 往返与 TTS MQTT 分离、故意乱序及重复 MQTT、MCP 往返、跨设备通配订阅拒绝。
  隔离测试容器和测试数据卷已清理。
- 生产网关使用已有设备身份通过 OTA，返回 `transport_mode=mqtt_websocket`。
  通过内网 MQTT/WSS 网关连接真实小智后端，hello 返回 Opus、16000 Hz、单声道、60 ms；
  发送 goodbye 后结束测试，未发送用户对话内容或调用设备工具。
- TLS 配置 `nginx -t` 通过；本机使用域名校验证书，TCP 9443、8884 均成功建立 TLS。
  网关健康状态为 `mqtt_ready=true`。
- 用户放行云端端口后，从本地电脑直连服务器公网 IP，并保留正式域名的 TLS 证书校验：
  HTTPS OTA 返回混合配置；MQTT TLS 8884 鉴权及订阅成功；WSS 9443 鉴权及音频通道
  连接标记成功；hello 经 MQTT 发布、桥接真实后端后再经公网 MQTT 返回，序号和 epoch
  校验通过，音频参数为 Opus、16000 Hz、单声道、60 ms。测试发送 goodbye 后结束，
  未发送用户音频或调用设备工具。
- 17:40 起监视真实设备串口：Wi-Fi 自动重连、HTTPS 证书验证、混合模式、服务连接、
  音频 hello 及 MCP initialize/tools/list 均成功。双 TLS 和音频通道就绪时，
  内部空闲内存 41135 字节、最大连续块 25600 字节，PSRAM 空闲约 7.25 MiB。
- 用户实际唤醒并询问“现在几点了”：日志记录 Wake word detected、Conversation awakened、
  Opus 16k/mono/60ms 监听、问题识别、回答文本、TTS 开始、播放队列排空并恢复监听。
  本次监视未见错误级日志、重启、断线或排序超时；根据用户要求结束监视并释放 <PORT>。
  串口日志保存在本地 `tmp/hybrid-device-serial.log`，敏感票据已脱敏。

## 尚未完成

本次已完成真实设备的一轮语音链路验证。长时间连续对话、网络故障恢复及长期内存
稳定性尚未进行压力测试；播放完成依据固件队列排空日志，声学效果未做量化测量。

协议、部署、认证和回退步骤见 [网关说明](../gateway/README.md)。
