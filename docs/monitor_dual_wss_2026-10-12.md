# ESP32 监控视频与音频双 WSS（2026-10-12）

ESP32 已改为两条并行 WSS：音频使用 `/xiaozhi/hybrid/audio/`，JPEG 使用独立 `/xiaozhi/hybrid/video/`。JSON 控制继续走 MQTT。固件已烧录 <PORT>，仅写入 `0x10000` 应用分区，哈希校验通过；后端网关与 9443 TLS 入口已部署。

## 实现

- 视频连接在开启监控时建立，复用 OTA 票据、设备身份和 TLS 证书校验，通过 `Hybrid-Epoch` / `XZV0` 核对当前音频会话。停止监控释放视频连接，重新开启重新握手。
- JPEG 使用原 4000 字节分片与 12 字节 `MJF0` 头，直接发送到视频 WSS；不再使用 `XZ01` 或消耗音频/JSON 序号。双向 Opus 继续使用原有音频有序协议。
- App 和 SDK 分别使用独立视频发送锁，音频上传不会等待视频发送锁。聊天句柄撤销时同步等待两类发送方，防止销毁后继续访问。
- 第二条 TLS 握手先于相机初始化。首次实机发现 DMA 内存仅剩约 1 KB、AES 写入分配失败，后将项目 Hybrid 排序任务的 4096 字节栈迁到 PSRAM。停止方确认退出后配套 WithCaps 删除；保留现有 LCD 24 行双 DMA 缓冲及相机画质。
- 原有合并 TLS 写入适配同时支持 `XZ01` 和独立 `MJF0`；socket 选项日志按连接记录变化，避免两条连接交替上传时逐包刷屏。
- 视频异常会结束本轮监控；设备音频断线会一起清理视频。语音 AI 上游空闲关闭时，网关继续保留正在运行的监控媒体，监控停止后再结束旧会话并正常重连。未改变语音服务全局超时配置。
- 网页仍使用原监控入口，无需调整网页协议。后端兼容旧固件经音频入口上传 JPEG，新固件使用独立视频入口。

## 验证

最终固件 60 秒实测收到 **839 张 JPEG、954 包设备音频**，发送 **956 包 16 kHz/mono/60 ms 下行 Opus 静音音频**。首末帧间速率约 **14.7 fps**，JPEG 平均约 5071 字节，未提前结束，未发现 JPEG 首尾标记错误或 AES 分配失败。停止后串口确认恢复 WakeNet 待机。

服务器 `netstat` 同时看到同一设备公网地址至 9443 的两条 ESTABLISHED 连接，Nginx 视频入口返回 101。监控就绪时内部 free=12939、DMA free=5151、DMA largest=4608 字节。抽取 JPEG 已做视觉检查。

重新开启监控成功，但第二轮在设备启动约 192 秒时被旧 AI 上游空闲关闭连带中断；这轮不算完整 30 秒验收。后端随后修复上游关闭对监控的连带影响，新增回归测试验证上游实际关闭后视频、音频上行和音频下行仍可传输，停止监控后旧音频会话正常关闭。修复后的长时间硬件验证未执行。

后端 17 项测试通过，覆盖设备身份/epoch、重复视频连接拒绝、媒体分离、断线清理、AI 上游空闲关闭以及现有 MQTT/灯控功能。实际固件源码在普通栈与 PSRAM 配置下通过 AddressSanitizer / UndefinedBehaviorSanitizer 排序、独立视频锁/序号、握手错误、超时清理、重新开启和故障隔离测试；主机受限的 LeakSanitizer 单独关闭。合并写入、发送诊断、音频控制及网页视频/重采样回归通过。

下行使用静音包验证设备解码/播放链路，本轮未做人耳音质验收。按用户要求不做同场景帧率对比，不能据此声称帧率提升。

## 文件和备份

证据位于 `output/dual_wss_2026-10-12/`：`flash-final.log`、`build-final.log`、`board-final.log`、`duplex-final1.log`、`duplex-final2.log`、`parallel-connections.log`、`endpoint-validation.log`、`gateway-tests.log`、`firmware-host-tests.log` 和 `deploy-final.log`。

最终应用大小 `0x3fd440`，4 MiB 分区剩余 `0x2bc0` 字节；镜像 SHA256：`b816c8d52bbdb2b077201b2465f1766a432630f25ae6ea704c71f145b63f0807`。最终镜像为 `firmware-dual-wss.bin`；烧录前板上完整应用备份为 `firmware-device-before.bin`，未擦除 NVS、身份或模型。

服务器原文件和镜像 ID 保存于 `<backup-dir>`；原镜像标签 `xiaozhi-hybrid-gateway:before-dual-wss-20261012`。部署仅更新 hybrid 网关和对应 TLS 路由。
