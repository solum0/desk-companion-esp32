# 监控上传优化方案：官方源码与 GitHub 调研

日期：2026-10-11。对象：ESP32-S3 / OV3660 / ESP-IDF 5.5.5，QVGA JPEG，设备 Opus 与视频共享 WSS。此次为调研，没有编译、烧录或后端部署，也没有新增实机帧率结论。

当前会话未暴露 ESP 专用 MCP；本地 Codex 配置也没有 ESP MCP 服务项。使用 GitHub MCP 读取官方和开源仓库，并核对本地依赖源码及官方 5.5.5 文档。

## 现有证据

用户提供的三个完整窗口：464 帧 / 30.129 秒 = 15.40 fps，平均 JPEG 3912 字节，97 帧需要多片，即约 20.9%。加权平均队列等待 11.49 ms/帧、App 媒体锁等待 20.63 ms/帧、SDK 发送 28.95 ms/帧、整帧发送 53.32 ms/帧。整帧发送已包含锁和 SDK 时间。

当前固件已使用采集/发送独立任务、三相机帧缓冲、单槽最新帧队列、WebSocket 独立 TX 锁、关闭 Wi-Fi 省电、AMPDU TX、TLS 外部内存分配、TCP 发送缓冲 11520 字节。旧记录已有 NODELAY 开关对照，没有观察到独立收益。不能把这些当作尚未采用的新优化。

此前独立采集约 27.1 fps；它来自历史分段测试，不能当作这轮在线状态的采集保证。日志中的 NO-SOI、NO-EOI、EOF 溢出仍需记录，但现有证据优先指向共享发送瓶颈。

## 1. 保持协议和画质，测试合并 WebSocket 写入

[ESP-IDF 5.5.5 transport_ws.c](https://github.com/espressif/esp-idf/blob/v5.5.5/components/tcp_transport/transport_ws.c) 的 `_ws_write()` 先检查可写，再分别写 WebSocket 头和负载；当前上游 master 也仍保留此结构。固件日志每个媒体包的 writes=2，与源码一致。

候选实现：在 SDK 私有传输适配内构造连续的“WebSocket 头 + 掩码负载”，使用一次底层传输写入。保持握手、证书校验、mask、FIN/opcode、Ping/Pong、错误处理和超时语义；处理短写与部分发送后连接失败。优先使用公开传输 API 和组件内适配，不读取 WebSocket 私有结构，不修改系统安装目录。

现有 `esp_websocket_client_config_t.ext_transport` 是可研究的公开接入点，需要验证外部传输所有权和重连清理。新增缓冲宜预分配并放 PSRAM，避免每包分配。

这是针对两次写入的优化假设，并非找到现成的客户端性能修复。[官方 HTTP WebSocket 服务端](https://github.com/espressif/esp-idf/blob/master/components/esp_http_server/src/httpd_ws.c) 已对短帧采用一次写入，但其背景是关闭连接时的数据完整性，不能据此宣称本项目吞吐已获验证。单次传输写入也不保证底层只生成一个 TCP 包。

观察指标：writes/packet、poll、header/payload、音频持锁时间、整帧发送、完整 JPEG 接收 fps、断线和音频到达间隔。原有不同层级的计时存在包含关系。

## 2. 按长 RTT 负载调整 TCP 发送缓冲

[官方 5.5.5 Wi-Fi 性能文档](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32s3/api-guides/wifi.html#how-to-improve-wi-fi-performance) 明确说明发送缓冲影响吞吐，也占用应用内存；PSRAM 模式下 Wi-Fi TX 为静态 DMA 缓冲，不能直接套用无 PSRAM 的动态 TX 建议。

候选对照：TCP SND_BUF 11520 → 14400 → 17280，逐档测试，其余参数不变。这些是基于本项目 MSS=1440 的实验档位，不是官方保证最佳值。先不增加当前 Wi-Fi 静态 TX 数量 8：用户日志内部 free 约 14 KB、DMA free 约 6 KB；多四个 1600 字节 TX 缓冲会消耗约 6.4 KB 内部 DMA 内存。

粗略说明：4 KB × 24 fps 约 96 KB/s，若 RTT 为 150 ms，仅视频约需 14.4 KB 在途数据，尚未包含音频和封装。当前 11.52 KB 有可能形成回压。此推算是容量规划，不能用另一时段的 RTT 快照反推这轮瓶颈比例。

既有记录中 5760 → 11520 曾改善帧率，是该方向的本项目依据；继续增大是否有效仍需验证。仅增大设备接收窗口不能直接解决上行发送缓冲不足。

## 3. 网络发送使用独立 PSRAM JPEG 缓冲

[ESP32-CAM_MJPEG2SD 的采集实现](https://github.com/s60sc/ESP32-CAM_MJPEG2SD/blob/master/src/mjpeg2sd.cpp) 将 JPEG 复制到独立 streamBuffer；[发送实现](https://github.com/s60sc/ESP32-CAM_MJPEG2SD/blob/master/src/streamServer.cpp) 在独立任务中消费该缓冲，网络发送不直接占用原相机 fb。

当前工程发送任务一直持有相机 fb，全部分片完成后才归还。候选修改：采集任务复制 JPEG 到预分配 PSRAM 缓冲池后立即归还相机帧；发送任务使用池中的不可变缓冲；只保留一个最新待发送帧。发送中、待发送、采集写入三种所有权应分开，超长帧不得越界；取消、失败和停止均释放对应槽。

这能消除网络持帧造成的供帧限制，但增加一次复制，且不能单独提高网络可发送的数据量。需要分别观察 capture fps 和 send fps。开源项目的本地流媒体/录像数字不代表本项目公网 WSS + Opus 帧率。

## 4. 可接受画质变化时，减少跨分片 JPEG

[esp32-camera README](https://github.com/espressif/esp32-camera/blob/master/README.md) 说明 OV 系列 jpeg_quality 数值越小，质量越高。当前为 20；可独立对照 24、28，观察 JPEG 的 p50/p95 和超过 4000 字节的比例，目标是多数自然场景帧落在一片内。画质降低和大小收益均依赖场景，不能保证固定帧率。

直接把分片改成 8 KB 不是单行修改：Hybrid 当前拒绝 size>4084，设备侧 WebSocket 缓冲 4096，部署网关设备媒体端 max_msg_size=4096。必须联动修改并验证音频等待，否则可能让单个大视频包更长时间占用音频连接。

## 5. 若共享 WSS 仍限制上传，再分离视频连接

候选路线：保持现有音频/控制链路，新增设备主动连接的专用视频 WSS、独立有界最新帧队列和视频序号，不纳入原音频/MQTT统一序号。后端新增视频鉴权/绑定、监控生命周期与重连清理；网页可继续从现有监控接口接收完整 JPEG。

第二条连接能分离应用锁和 TCP 队头等待，但仍共享 Wi-Fi、CPU、内存及公网带宽。第二次 TLS 握手的内部内存和应用容量必须先检查，不能保证一定优于单连接。删除 App 锁不会消除 Hybrid 和 WebSocket 的下层串行发送，还会影响生命周期安全。

网关当前设备接收和有序处理分开；后者 await 浏览器发送。后端有界队列/最新视频帧转发可改善慢浏览器时积压，但没有证据表明它是当前 15.4 fps 的主因。

## 长期路线：Espressif WebRTC

[esp-webrtc-solution Releases](https://github.com/espressif/esp-webrtc-solution/releases) 记录 videocall_demo 的 ESP32-S3 支持。[示例代码](https://github.com/espressif/esp-webrtc-solution/blob/main/solutions/videocall_demo/main/webrtc.c) 明确使用 MJPEG over DataChannel，音频示例为 G711A；[esp_peer](https://github.com/espressif/esp-webrtc-solution/blob/main/components/esp_peer/README.md) 支持 Opus，以及有序/无序、可靠/不可靠数据通道。

可保留 OV3660 JPEG，研究 DataChannel 传图，网页自行解码 JPEG；不是简单把 MJPEG 设置为浏览器原生视频轨就完成。需要新增信令、ICE/STUN/TURN、网页接收和设备适配，并评估内存、Flash和音频采样参数。示例的可靠传输和大缓存不能直接照搬成低延迟配置。这是长期媒体架构路线，不是当前工程的轻量补丁。

## 推荐执行顺序与验收

先在 quality=20 下，逐项对照“合并写入”“TCP 发送缓冲”“独立 JPEG 缓冲”，每次只改变一个变量；可接受画质取舍后再试 quality=24/28。前三项不足时，评估专用视频 WSS；WebRTC 放在后续完整媒体升级中。

每档保持同一分辨率、场景、光照、音频负载和后端客户端，采集至少 60–90 秒并重复；同时记录串口完整统计窗口、云端完整 JPEG fps、分片比例、音频间隔、内部/PSRAM/DMA内存及重连。最终还需长时间运行与停止/重启监控验证。若进行本地 WS/WSS 与云端 WSS 对照，可进一步分离相机、TLS 和公网影响。

稳定 24 fps 的要求是云端完整接收与网页显示均持续达到目标，音频和生命周期正常。任何调研来源、瞬时峰值或理论带宽都不能代替这项验收。
