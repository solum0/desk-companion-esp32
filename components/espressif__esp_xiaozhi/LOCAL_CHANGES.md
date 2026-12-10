# 项目内小智组件

来源：Espressif `esp_xiaozhi` 0.1.2，源代码提交及许可保留在
`idf_component.yml` 和 `license.txt`。此目录通过主组件的 `override_path`
作为项目内依赖参与构建。

项目改动：

- `src/esp_xiaozhi_websocket.c` 的 WebSocket 配置显式设置
  `network_timeout_ms = 10000`，与原驱动默认值一致；5000 ms 重连间隔不变。
- WebSocket 收发缓冲显式设为 4096 字节，与混合协议/网关上限一致；
  JPEG 使用 4000 字节数据分片；独立视频 WSS 只保留一个 12 字节 MJF0 头。
- WebSocket 二进制音频发送改为 1000 ms 有界等待并校验完整发送长度，
  避免上传长期占用 App 媒体互斥锁；Middleware 已用独立上传任务隔离网络等待。
- 独立视频连接使用 5000 ms 有界发送等待，容忍短暂 TCP 背压；音频仍为 1000 ms。
  发送失败记录通道、实际长度、期望长度及超时，部分写入失败仍关闭连接，不重发损坏帧。
- OTA 新增显式 `transport_mode: "mqtt_websocket"`。配置、MCP 传输和聊天模块传递混合模式，
  不将同时存在两个配置误判为混合模式。
- 私有 SDK 适配 `esp_xiaozhi_hybrid.c` 管理 MQTT JSON/WSS Opus 双通道、统一排序、
  重复消息、连接代号及故障清理。App 不包含底层 MQTT/WebSocket 驱动头。
- 混合模式等待 MQTT SUBACK，使用 QoS 1 和断线遗嘱；原有模式继续保留。
- 私有 `esp_xiaozhi_send_trace.c` 通过链接包装公开调用，统计监控视频/音频的
  Hybrid 锁、WebSocket 发送锁、socket 可写检查以及 TLS 头/负载写入耗时。
  这是 SDK 的私有性能适配边界，不向 App/Middleware 公共头暴露传输句柄；
  不修改托管组件或 ESP-IDF 源码，不读取 WebSocket 私有结构。
  TLS write 包含其内部 poll，字段有包含关系，不能全部相加。
- `ESP_XIAOZHI_SEND_TRACE` 可关闭计时，`ESP_XIAOZHI_WS_TCP_NODELAY` 控制
  混合二进制 WebSocket 的 socket 选项并读回验证；默认关闭 NODELAY。
  `ESP_XIAOZHI_SEND_AB_TEST` 只供实机对照，正常配置关闭；重连会重新核对选项。
  App 音频生命周期锁和 Hybrid 序号锁继续保留，维持音频/JSON 顺序；视频使用独立锁。
- `ESP_XIAOZHI_WS_COALESCE` 为项目 Hybrid / MJF0 的 16～4096 字节二进制包合并
  WebSocket 头和已 mask 负载，典型路径仅调用一次底层 write；原厂仍负责头、mask、
  TX 锁、Ping/Pong 和连接状态。每个连接预分配 4104 字节 PSRAM，任务注册只在同步
  send_bin 调用内有效。短写使用同一截止时间补齐；部分发送后失败返回错误，由 SDK
  中止连接。不认识的头在发送前回退原路径，其他协议及控制帧沿用原实现。
  不使用会重置 RX 状态的 WebSocket payload getter，不读取 transport 私有结构。
  统计中的 writes 表示真实底层 write 次数，合并后 header=0，完整写入计入 payload；
  单次 write 不等于单个 TCP 包。升级 ESP-IDF 后须重新验证写入调用顺序及主机测试。
- MCP 同步收发适配将后端复用的数字/字符串请求 ID 转为内部唯一 ID，
  返回时恢复原 ID。SDK 的重复 ID 校验不变；协议错误响应同样发送并释放。
  此适配沿用当前同步请求模型，不提供异步 MCP tasks 或取消映射。
- 监控开启时新增独立视频 WSS：由音频入口派生 `/video/`，复用票据并核对
  `Hybrid-Epoch` / `XZV0`。JPEG 不占音频序号或发送锁；视频失败只结束监控。
  Hybrid 排序任务在 PSRAM 上使用 4096 字节栈，停止方等待退出后配套 WithCaps 删除，
  给新增 WSS 保留 AES DMA 内存；网络和 NVS 初始化任务仍用内部栈。
  TCP 选项诊断按各 socket 记录状态，避免双连接交替传输时逐包刷屏。

网关协议、部署与验证见 [gateway/README.md](../../gateway/README.md)。

- hello 特性中显式声明 `emoji=true`，供后端开启聊天心情生成和 `llm.emotion` 下发。心情通过原有 `CHAT_EMOJI` 回调传递，组件不创建表情 UI。

升级上游时重新核对这一配置，保留证书校验和连接清理逻辑。

- OTA 上报使用实际应用描述符的宏版本，增加板型、资源版本和 manifest schema；
  下发信息解析并释放镜像大小、SHA-256、板型、芯片和资源版本字段。
  下载准入、UI、有效确认与回滚由项目 App/Impl 实现，SDK 不直接写 Flash。

- hello 声明 `expression_config=1`。新增 `expression` 配置解析、标准类型的临时回调数据
  和配置应用回执 API；App 校验资源名称、复制快照并在图形锁内应用。接收回调不发送
  MQTT 或操作 LVGL，应用回执由主任务发送；配置不进入音频 WSS 数据流。
