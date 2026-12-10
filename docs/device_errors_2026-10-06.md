# ESP32-S3 设备报错与解决方案记录

整理日期：2026-10-06。工程：ESP32-S3 Desk Companion / 小智；硬件：ESP32-S3 N16R8；框架：ESP-IDF v5.5.5；语音组件：ESP-SR 2.5.4、esp_audio_codec 2.6.2。

本文汇总本次对话中的设备日志、排查结论和大概解决方案。原始依据为用户粘贴的 Wi-Fi 失败日志、附件中的配网及语音启动日志，以及最新的 WakeNet 崩溃回溯。TLS 和 Client-Id 问题另列为工程已有记录，其完整原始日志未包含在上述三份日志中。日志摘录省略设备标识、网络地址和配网 PoP。

## 1. 问题总览

| 问题或日志 | 判断 | 大概解决方案 | 截至整理时的状态 |
| --- | --- | --- | --- |
| Wi-Fi `malloc buffer fail`、RX 缓冲只分配 3/10、`ESP_ERR_NO_MEM` | Wi-Fi 所需内部 RAM/DMA 内存不足 | 提前初始化 Wi-Fi；静态 RX/TX 减为 6/8；语音延后至 BLE 关闭 | 后续实机日志已成功初始化 Wi-Fi 并获取 IP |
| Wi-Fi 清理 `Failed to unregister Rx callbacks`、`0x3001` | 初始化失败后的连带清理错误 | 优先解决前面的分配失败，完善启动失败资源回滚 | 后续日志未再出现这组错误 |
| `Startup failed: status=-3` | 上层传播的内存/任务创建失败状态 | 按此前最先出现的底层错误定位 | 原始启动失败链已被后续联网日志越过 |
| `Voice startup failed: status=-3; retrying` | 语音初始化仍受内部 RAM 压力影响 | 24 KB/16 KB 音频任务栈显式放到 PSRAM；普通 malloc 优先阈值降到 1 KB | 后续日志已到服务器连接及音频通道就绪 |
| BLE `Error setting advertisement data; rc = 30` | BLE 关闭期间的广告设置失败；30 为 `BLE_HS_EDISABLED` | 若持续影响配网，再检查停止期间断连回调重启广播的路径 | 本次仍成功保存凭据并结束配网；未做专项修复 |
| I2C `This driver is an old driver` | 使用旧版 I2C API 的迁移警告 | 后续统一迁移到 `driver/i2c_master.h`，同步检查依赖组件 | 未迁移；日志显示 I2C 和相关器件初始化成功 |
| Core 1 `LoadProhibited`，`EXCVADDR=0x10` | WakeNet `clean()` 路径访问无效指针 | 移除模式切换中的直接 clean；参考开源实现使用 `DET_MODE_95` 并保留模型 | 编译通过，最新修改尚待实机验证 |
| TLS `mbedtls_ssl_setup -0x7F00`（工程已有记录） | TLS 动态内存分配失败 | `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`，将 TLS 动态内存放到 PSRAM | 最新日志已完成证书校验和服务器连接 |
| 空 Client-Id / WebSocket 身份不一致（工程已有记录） | 首次启动身份生成、持久化和发送时序不一致 | 网络请求前生成并持久化 UUID，统一用于请求和会话 | 已有身份日志，最新日志连接成功；缺少独立协议复测记录 |

## 2. Wi-Fi 初始化内存不足

### 关键日志

```text
W wifi:malloc buffer fail
I wifi:Init static rx buffer num: 3
E wifi:Expected to init 10 rx buffer, actual is 3
W wifi_init: Failed to unregister Rx callbacks
E wifi_init: Failed to deinit Wi-Fi driver (0x3001)
E wifi_init: Failed to deinit Wi-Fi (0x3001)
E desk_network: Wi-Fi/provisioning startup failed: ESP_ERR_NO_MEM
E desk_companion: Startup failed: status=-3
```

### 排查结论

Wi-Fi 初始化需要的静态 RX 缓冲没有分配齐：目标为 10 个，实际只有 3 个。最先出现的分配失败是这条错误链的排查入口，后面的 Wi-Fi 清理错误和上层 `status=-3` 属于连带现象，不宜逐条作为独立根因处理。

Wi-Fi 静态缓冲需要内部 DMA RAM。显示、BLE、语音等模块也会使用内部 RAM，初始化顺序和同时存在的资源会影响能否成功分配。开启 Wi-Fi/LwIP 优先使用 PSRAM，不能迁移全部静态 DMA 缓冲。

### 已实施的方案

1. 在显示和语音初始化之前创建 STA netif、初始化 Wi-Fi 驱动，提前分配其常驻资源。
2. 将静态 RX 数量从 10 改为 6，静态 TX 从 16 改为 8，RX BA 窗口设为 6；动态 RX 仍为 32。
3. 语音初始化移到获取 IP 之后；首次配网还要等待 BLE 配网服务停止并释放资源。
4. 网络准备流程支持重复调用，启动后续阶段失败时释放已预分配的网络资源。
5. 添加内部 RAM、DMA 剩余量和最大连续块日志。

缓冲缩减约减少 19 KB 常驻内存，代价是高负载时吞吐能力可能下降。

### 后续验证

附件日志已显示静态 RX=6、TX=8，并顺利完成 Wi-Fi 连接、获取 IP、保存凭据及关闭 BLE。最新日志进一步显示服务器连接成功，说明原始 Wi-Fi 初始化失败已被越过。

## 3. 配网成功后语音启动失败

### 关键日志

```text
desk_memory: before_voice_start: internal free=90419 largest=31744;
             PSRAM free=8320068 largest=8257536; TLS=PSRAM
desk_wakeword: WakeNet ready: model=wn9_nihaoxiaozhi_tts, chunk=512
lmd2718: LMD2718 PDM ready
ns4168: NS4168 I2S1 ready
E desk_voice: Voice startup failed: status=-3
W desk_startup: Voice startup failed: status=-3; retrying
```

约 10 秒后的重试仍然失败。项目状态码 `-3` 表示 `DESK_COMPANION_STATUS_NO_MEMORY`，包括内存或任务创建失败。

### 排查结论

此时 PSRAM 基本空闲，但内部 RAM 总量约 90 KB，最大连续块仅约 31 KB。原来的采集、播放任务栈分别需要 24 KB 和 16 KB；普通任务创建 API 仍使用内部 RAM，栈与其他常驻对象会争用该区域。

原日志没有打印语音失败的具体阶段，因此不能仅凭这份日志确认是哪一次分配失败。修复针对明确存在的内部栈占用问题，并补充失败阶段，便于后续继续定位。

### 已实施的方案

1. 使用 `xTaskCreatePinnedToCoreWithCaps()`，显式以 `MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT` 分配音频任务栈。
2. 保持采集 24 KB、播放 16 KB 的栈容量、优先级及 CPU1 绑定；任务控制块仍由内部 RAM 承担。
3. 工作任务结束时发出 DONE 信号，由控制任务使用 `vTaskDeleteWithCaps()` 配套删除；部分创建失败也执行同样的回滚流程。
4. 将 `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` 从 16384 降到 1024，使较大的普通 malloc 分配优先尝试 PSRAM。
5. 增加 `wakeword`、`opus_codec`、`audio_buffers`、`playback_queue`、`capture_task`、`play_task` 等失败阶段及回滚前内存日志。

仅打开允许外部任务栈的配置，不会让普通任务创建自动把栈分配到 PSRAM。模型初始化、HTTP 配置、Flash/NVS 操作继续由内部栈的启动任务执行。

### 后续验证

最新实机日志已出现 `Xiaozhi connected to server` 和 `Audio channel ready`。语音启动失败不再阻止启动流程，随后暴露了下一节的 WakeNet 模式切换崩溃。

## 4. 音频通道就绪后的 WakeNet 崩溃

### 关键日志与调用链

```text
esp-x509-crt-bundle: Certificate validated
desk_startup: Xiaozhi connected to server
desk_startup: Audio channel ready; say 你好小智 to start conversation
desk_memory: audio_channel_ready: internal free=51363 largest=25600;
             PSRAM free=7639740 largest=7602176; TLS=PSRAM
Guru Meditation Error: Core 1 panic'ed (LoadProhibited)
EXCVADDR: 0x00000010

dl_convq_queue_bzero
  ← model_clean
  ← desk_companion_wakeword_reset
  ← voice_capture_task
```

该日志固件的 ELF SHA256 前缀为 `138fd10ee`。

### 排查结论

原代码在采集任务发现语音模式变化时调用 `desk_companion_wakeword_reset()`，该接口直接执行 `s_wakenet->clean(s_model)`。首次从暂停进入唤醒待机时也会执行，因此尚未开始正常唤醒检测就可能触发这条路径。

回溯和对应 ELF 反汇编表明，`dl_convq_queue_bzero` 收到了无效的队列指针，随后访问地址 `0x10`。这是已定位的崩溃触发路径；目前未确认内部队列为何无效，不能据此断言 ESP-SR 库自身存在已知缺陷，也不能排除其他状态或内存问题。

崩溃前仍有约 7.6 MB PSRAM，日志没有显示此次模型清理发生内存分配失败，不能将它直接归类为前两次 `ESP_ERR_NO_MEM`。

### 开源参考与已实施的方案

- [乐鑫 esp-skainet 直接 WakeNet 示例](https://github.com/espressif/esp-skainet/blob/master/examples/wake_word_detection/wakenet/main/main.c) 使用 `DET_MODE_95` 创建模型，然后按模型要求的块大小调用 `detect()`。
- [小智 EspWakeWord](https://github.com/78/xiaozhi-esp32/blob/main/main/audio/wake_words/esp_wake_word.cc) 使用 `DET_MODE_95`；Start/Stop 通过运行状态及输入缓冲控制检测，保留模型，不直接调用模型 `clean()`。
- [小智 S3 的 AFE 音频引擎](https://github.com/78/xiaozhi-esp32/blob/main/main/audio/engines/afe_audio_engine.cc) 通过 AFE 管理检测和前端状态。本次没有迁移完整 AFE，继续使用现有单麦克风、半双工的直接 WakeNet 路径。

本工程已将创建模式从 `DET_MODE_90` 改为 `DET_MODE_95`；删除 `desk_companion_wakeword_reset()` 及模式切换中的调用。切换模式只丢弃未完成的上传 PCM 帧，暂停期间保留模型，停止采集任务后再销毁。恢复待机仍保持 300 ms 播放尾音屏蔽。

### 验证状态

ESP-IDF v5.5.5 编译成功；新 ELF 中已没有 `desk_companion_wakeword_reset` 符号。应用大小为 `0x2e0af0` 字节，4 MB 应用分区剩余约 28%。构建日志见 [WakeNet 修复构建日志](本地日志)。

**本次最新修改尚无烧录后的实机反馈。** 需要验证首次进入待机、首次唤醒、回答播放，以及会话回到待机后的再次唤醒。

## 5. BLE 停止期间的广告设置错误

### 关键日志

```text
NimBLE: GAP procedure initiated: terminate connection
E protocomm_nimble: Error setting advertisement data; rc = 30
wifi_prov_mgr: Provisioning stopped
desk_network: Provisioning service stopped
```

本地 ESP-IDF v5.5.5 的 NimBLE 头文件将 30 定义为 `BLE_HS_EDISABLED`。本地 protocomm 的断连事件会尝试恢复广告；结合日志时序，推测关闭 BLE 时断连回调仍尝试设置广告，遇到已禁用的 Host。

这是基于代码和时序的判断，尚未做专门复现。该次配网已经成功保存凭据并进入语音启动，所以它没有阻止本次配网完成。当前未修改 SDK 这条路径。若后续持续影响配网，可检查停止标志和断连/广告完成回调，确保关闭期间不再恢复广告，再用匹配的 SDK 版本验证。

## 6. 旧 I2C 驱动警告

```text
W i2c: This driver is an old driver, please migrate your application code
       to adapt driver/i2c_master.h
```

这是旧驱动 API 的迁移提示。后续日志显示 I2C0、PCA9557、显示及触摸初始化成功，当前没有依据将它判定为内存不足或 WakeNet 崩溃的原因。

大概方案是后续统一迁移 I2C 平台实现及依赖适配到新 master API，并检查总线、设备句柄的创建和释放。此次没有实施迁移。

## 7. 工程已有的 TLS 和身份问题记录

以下内容由工程 README 和现有配置、实现补充，完整原始错误日志不在本次保存的上述日志片段中。

### TLS 内存分配失败

工程已有记录：`mbedtls_ssl_setup -0x7F00` 为 TLS 内存分配失败。解决方向是在保留证书校验和默认接收容量的前提下，启用 `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`，并在语音启动、HTTP 请求前后、音频通道就绪时输出内存快照。

当前配置已启用 TLS 外部内存分配。最新日志显示 `TLS=PSRAM`、证书校验成功、服务器连接成功，说明该次连接已越过 TLS 初始化和握手阶段。

### 首次启动空 Client-Id / 身份不一致

工程已有记录：SDK 首次启动可能发送空 Client-Id，服务端可能按 MAC 签发 token，随后会话仍使用空 Client-Id，造成身份不一致或拒绝连接。解决方向是在网络请求前生成、持久化小智 UUID，并让配置请求及 WebSocket 会话使用同一 Client-Id。

现有实现已经提前初始化设备身份，附件日志中可见非空 Client-Id。此处未保存具体拒绝码，不能补写为已确认的 HTTP 401/403。普通烧录保留 NVS 和现有绑定。

## 8. N16R8 为什么仍会提示内存不足

N16R8 的 16 MB 是 Flash，用于程序和模型存储；8 MB 是外部 PSRAM。芯片内部 RAM 是另一类资源，部分驱动、DMA 对象、任务控制块等仍要求内部内存。

还要区分“总剩余量”和“最大连续块”。内部 RAM 即使累计剩余 90 KB，也不意味着一定能找到两块分别供 24 KB、16 KB 任务栈使用的内存，并同时满足其他常驻对象的分配。PSRAM 剩余容量不能直接代替带内部内存约束的连续块。

本次处理分别调整了 Wi-Fi 初始化顺序与缓冲数量、音频任务栈的分配能力、普通 malloc 优先阈值，以及 TLS 分配位置。后续排查应同时关注 `internal free`、`largest`、DMA 和 PSRAM 数据。相关机制见 [乐鑫外部 RAM 说明](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-guides/external-ram.html)；该 stable 页面版本可能随官方发布更新，项目实现以 v5.5.5 本地 SDK 为准。

## 9. 容易误判的日志

- `main_task: Returned from app_main()`：表示入口函数返回。本工程后续工作由 FreeRTOS 任务和事件回调执行，因此这条日志本身不表示设备退出或崩溃；应检查此前是否已有启动失败。
- 重启日志中的 `Saved PC: ... wait_for_flushing`：不能代替本次 panic 回溯作为根因。此次异常明确发生在 WakeNet 的清理调用链，不能仅因 Saved PC 指向 LVGL 就认定显示刷新导致崩溃。
- `Certificate validated`、`Audio channel ready`：说明证书校验、连接或音频通道达到相应阶段，不代表本地唤醒和多轮对话已经全部通过实机验证。

## 10. 当前关键配置与修改位置

```text
CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM=6
CONFIG_ESP_WIFI_STATIC_TX_BUFFER_NUM=8
CONFIG_ESP_WIFI_RX_BA_WIN=6
CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM=y
CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=1024
CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y
```

配置已同时反映在当前 `sdkconfig` 和 `sdkconfig.defaults`。已有 sdkconfig 的项目不能仅修改 defaults 后假定当前配置自动同步。

| 文件 | 相关处理 |
| --- | --- |
| [网络实现](../main/Impl/Desk_Companion_network_esp32.c) | 提前初始化 Wi-Fi、BLE 停止后通知就绪、内存日志 |
| [启动入口](../main/Desk_Companion_startup.c) | 启动失败时释放预分配网络资源 |
| [应用启动服务](../main/App/Desk_Companion_xiaozhi_app.c) | 延后语音初始化、失败重试、会话状态协调 |
| [语音模块](../main/Middleware/Desk_Companion_voice.c) | 音频任务生命周期、失败阶段、移除模式切换清理调用 |
| [语音内存适配](../main/Impl/Desk_Companion_voice_memory_esp32.c) | PSRAM 缓冲/任务栈、WithCaps 创建删除、内存快照 |
| [WakeNet 适配](../main/Impl/Desk_Companion_wakeword_esp32.c) | DET_MODE_95、保留模型、移除 reset 实现 |
| [身份适配](../main/Impl/Desk_Companion_xiaozhi_identity_esp32.c) | 提前生成并持久化 Client-Id |
| [默认配置](../sdkconfig.defaults) | Wi-Fi、PSRAM、TLS 配置 |

## 11. 烧录与后续实机验证

在 ESP-IDF v5.5.5 环境执行，COMx 替换为实际串口：

```powershell
. <local-idf-path>
idf.py build
idf.py -p COMx flash monitor
```

使用完整 flash，包含分区表、应用和语音模型；正常更新无需 erase-flash，保留 Wi-Fi 凭据和设备身份。

建议按顺序验证：

1. 有已保存凭据时开机，确认 Wi-Fi 初始化、获取 IP、语音启动和 TLS 连接成功。
2. 如需验证首次配网路径，确认 BLE 关闭后才启动语音，并观察 rc=30 是否只出现在关闭阶段。
3. 确认 WakeNet 启动日志包含 `mode=DET_MODE_95`，首次进入待机不再触发原 clean 调用链。
4. 说“你好小智”，完成上传、服务端识别和回答播放。
5. 等待会话回到唤醒待机，再次唤醒；重复多轮，观察内存是否持续下降或出现新回溯。

Wi-Fi 和语音启动修复已由后续日志验证越过原失败阶段；最新 WakeNet 修改目前只有编译和 ELF 检查结果，不能记录为整机已稳定运行。
