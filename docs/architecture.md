# Desk Companion 实现层

本地硬件/平台实现保留在 ESP-IDF `Impl` 组件，App 启动服务由 `main` 组件中的 `App` 目录承载。按职责分层，不制造空组件。

| 位置 | 职责 |
|---|---|
| `main/main.c`、`main/Desk_Companion_startup.c` | composition root：初始化、实现绑定和启动 |
| `main/App/Desk_Companion_xiaozhi_app.c/.h` | App：扫码/激活提示、联网后获取云端配置、会话生命周期 |
| `main/Middleware/Desk_Companion_voice.c/.h` | Middleware：音频帧组装、Opus 编解码、播放队列、唤醒和录音模式 |
| `main/Impl/Desk_Companion_*.c/.h` | 器件驱动、GPIO/I2C/I2S 实现及 LVGL 显示绑定 |
| `main/Impl/private` | 板级引脚、MCU 适配契约、原厂句柄和错误转换 |
| `main/Impl/Desk_Companion_network_esp32.c` | Core 平台网络适配：NVS、netif、Wi-Fi、官方 BLE 配网移植绑定 |
| `main/Impl/Desk_Companion_xiaozhi_identity_esp32.c` | Middleware 私有平台 port：小智 SDK 持久化身份兼容适配 |
| `main/Impl/Desk_Companion_afe_esp32.c`、`Desk_Companion_voice_memory_esp32.c` | Middleware 私有平台 port：ESP-SR AEC/唤醒、模型装载、PSRAM 缓冲区分配 |
| `managed_components` | 组件管理器维护的小智协议及硬件/显示依赖 |

公开器件接口使用标准 C 类型和 `desk_companion_status_t`，原厂句柄保持在私有头文件中。文件名统一使用 `Desk_Companion_` 前缀；原器件函数的 snake_case 名称保留，所有 include 和源文件注册同步更新。

`Impl` 不依赖启动入口或 App。网络模块只上报由自身定义的标准 C 回调，由 composition root 绑定到 App；App 不包含网络适配头文件，也不直接调用 Wi-Fi/NVS 驱动。图形通过 BSP 导出的锁接口操作 LVGL，背光通过 BSP 接口控制。

官方配网管理器依赖 Wi-Fi/netif/NVS，平台选择集中在 `Desk_Companion_network_esp32.c`，是 IDF 框架绑定的私有移植边界。小智 SDK 的事件和会话类型仅留在 App 私有 `.c` 中，用于第三方协议绑定；公开头文件不泄漏 Vendor 类型。该范围选择 FreeRTOS，不宣称 RTOS 可移植。

BLE 配网使用 NimBLE Host 和官方 `wifi_prov_scheme_ble`，只创建 Wi-Fi STA netif。二维码传输类型为 `ble`，使用 Security 1 与随机 PoP。配网结束由 manager deinit 停止 BLE 服务；不调用永久释放蓝牙控制器内存的 handler，以保留同次启动中网络 stop/start 的能力。

`esp_xiaozhi` 0.1.2 在 UUID 缺失时返回空身份，私有平台 port 在 NVS 初始化后补齐 SDK 的 `board/uuid`，由 composition root 调用。NVS 与随机数原厂 API 仅留在该 port 内，App 不操作身份存储。已有 UUID 保留，读写失败阻止启动，避免 OTA 与 WebSocket 使用不同 Client-Id；后续 SDK 修复首次 UUID 生成后可移除此兼容适配。

联网事件只复制二维码及更新状态、唤醒任务。App 工作任务串行获取信息、创建/释放 MCP 和会话；网络代次变化会丢弃过期 HTTP 结果，避免断网重连发生在请求期间时启动旧会话。任务退出先清理会话，启动入口不包含业务循环。

App 控制唤醒后的对话、TTS 和空闲超时状态。voice 服务向上提供已编码音频和唤醒/播放排空事件，向下仅使用 BSP 录放音接口及标准 C 的平台 port 契约。Opus 与 FreeRTOS 类型留在 `.c`，ESP-SR 原厂句柄和 PSRAM API 留在私有 port；图形和音频服务互不依赖。工作任务发送 listen/abort，独立上传任务的音频发送与会话释放由互斥锁串行化，移除公开的上传句柄后才销毁 SDK。

AFE 结果/Opus 编码任务只用非阻塞队列交出编码帧，独立上传任务执行 App 回调。上传队列容量为 8 个 60 ms 帧，满时结束本轮聆听并报告错误，持续消费 AFE；每帧携带聆听代次，模式切换后尚未发送的旧帧被丢弃。正在发送的帧与会话释放仍由 App 媒体互斥锁串行化。WebSocket 音频发送等待限制为 1000 ms。

网络音频回调复制压缩包到 PSRAM 中的有界队列，`voice_decode` 独立解码后进入 2 帧 PCM 队列，`voice_play` 专门按 10 ms 块调节音量并写 I2S。两个任务不绑定核心，平台 port 隔离 ESP-IDF 的亲和性 API。PCM 队列满时只阻塞解码；代次检查和非阻塞入队在短锁内串行化，取消/停止期间每 10 ms 重试一次。接收、PCM 和结束标记都携带本地播放代次，取消后的已借用包不能混入新回答。保留 180 ms 开播预缓冲和 300 ms 等待上限。正常 TTS stop 写入静音排空 DMA 后再恢复录音；唤醒打断由音频事件立即静音/清 DMA，再由 App 发 abort/listen。TTS 状态与取消通过独立互斥锁串行化，硬件写入与取消也按块串行化，防止旧任务重新打开功放。

采集任务持续向 AFE 送入 MR：BSP 麦克风保存 10 ms DMA PCM、单调时间与序号，BSP 功放保存实际输出的 15 ms DMA PCM 和时间。扬声器使用 6 个 DMA 描述符、每块 240 样本（16 kHz 下名义总容量 90 ms）；回声历史保留 24 块、共 360 ms。Core 只负责统一 DMA 完成通知与停止/清零 TX；回调契约由 Core 定义，不包含 App/Middleware 头文件。ISR 中只复制固定大小 PCM 并通知任务，DMA、ISR 采集队列及参考历史放在内部 RAM，Opus/PCM 任务队列放在 PSRAM。BSP 按采集时间跨块拼接播放参考，缺失补零并由 Middleware 记录覆盖率。独立 AFE 结果任务在待机/播放时检测唤醒，聆听时把处理后的单声道 PCM 重组为 960 样本的 Opus 帧。ESP-SR 原厂类型仍收敛在私有 port。算法库 NSNet3 的任务 BSS 由项目链接片段迁移 PSRAM，不修改 managed_components。

当前板卡启用 8 MB PSRAM，mbedTLS 分配策略在项目配置中统一选择 external memory，覆盖 OTA HTTPS 和语音 WSS；保留 TLS 接收容量与证书校验。普通分配阈值设为 0，使 MCP/UI 小对象优先进入 PSRAM；显式要求内部 RAM/DMA 的分配不受影响。屏幕使用 20 行内部 DMA 缓冲，提醒服务两份任务快照由 App 链接片段定向放入 PSRAM，NVS 工作任务保持内部栈。容量诊断由私有 memory port 实现，App 只传入阶段标签，避免将 heap capability 原厂接口引入业务层；分配失败钩子只记录原子计数、大小与 capability，由后续任务日志报告，不在分配器回调中打印或分配内存。停止音频任务超时时保留回调所用的事件组与互斥锁，允许再次停止，不提前释放仍被使用的资源。

## 保留的硬件约束

相机预览 UI 与生命周期位于 `App/desk_companion_camera_preview.c`，像素转换位于 `App/desk_companion_camera_image.c`，仅调用 OV3660 公开 BSP 接口、图形锁和 LVGL/FreeRTOS。相机初始化、引脚、SCCB、DMA 与掉电仍封装在 `Impl/Desk_Companion_ov3660.c`。App 的 `audio_control` 独立任务拥有音频启停，网络任务只拥有协议会话；相机打开与资源释放完成通知采用标准 C 契约绑定到 App，再通过 FreeRTOS 事件组唤醒音频任务，不等待 HTTP 或协议操作。进入相机撤销音频目标，停止前通过 TTS 锁撤销生产方的可见 ready，在锁外等待 Middleware 任务退出；完成后才通知相机分配资源，退出相机完成资源释放后再恢复音频。音频自动启动同时要求网络就绪及本轮 TLS/hello 完成；网络任务先建立会话，不等待音频 ready，避免两者互相等待。断线、goodbye 和会话释放撤销通道就绪并通知音频任务停止；重连或相机退出均按最新握手状态决定是否重建音频。相机后台缓冲的像素转换在图形锁外执行，换源与 UI 更新在锁内执行。详细说明见 [相机预览与音频自动切换](camera_preview_2026-10-10.md)。

- I2C0 由 i2cdev 2.1.2 的新主机驱动管理。PCA9557 首次访问建立总线，触摸通过 `i2c_master_get_bus_handle()` 复用句柄，摄像头选择新 SCCB 驱动并复用端口 0；不能混用 legacy 驱动。Core 裸读写使用持久描述符缓存和互斥锁，避免新驱动句柄随临时描述符丢失。
- NS4168 使用 I2S1，16 kHz/16 bit/单声道；LMD2718 使用 I2S0 PDM，16 kHz/16 bit/单声道。
- ST7789P3 和 CST816D 的原厂句柄仅由 Impl 内部的 LVGL 绑定使用。显示适配不创建 UI，也不自动点亮背光。
- AHT20 提供初始化、单次读取和释放本地状态接口；调用方负责至少 2 秒的测量间隔和并发串行化。
- SDMMC 采用 1 位模式，摄像头、功放和显示复位/电源控制依赖 PCA9557 的板级配置。

构建验证限于 ESP32-S3。实际设备认证已从服务端日志确认；云端模拟客户端已完成 Opus→ASR→LLM→TTS 并解码到 16 kHz 单声道。新增本地音频及唤醒链路尚需上板验证，不能将云端链路测试视为麦克风、WakeNet 或功放的实测结果。

## 设备业务状态机

`App/desk_companion_device_state.c/.h` 定义标准 C 的设备业务状态模型，统一处理状态转换和准入规则。App 在原有状态锁中提交业务事件；模型不调用 RTOS、LVGL、网络或音频驱动。普通模式包含待机、唤醒、录音、播放、恢复录音等对话子状态；预览、监控、响铃、配网、关闭等业务模式互斥。响铃下可保留待处理唤醒，等响铃清理完成后进入对话。

`Desk_Companion_xiaozhi_app.c` 不再独立维护录音、播放、唤醒、响铃、监控和重配网的业务布尔状态，也不维护工作任务私有的对话有效标志。保留的网络就绪、通道握手、语音资源就绪、音频启停、监控资源存活和 TTS 包接收标志描述资源/协议事实，用于状态机准入和资源退出确认。状态变化日志由工作任务在锁外输出，公开只读接口 `desk_companion_xiaozhi_app_get_state()` 提供当前状态快照。

监控停止请求先进入 `MONITOR_STOPPING`，实际任务退出后才回到普通模式；停止超时保留资源标志并重试。预览 UI 打开失败通过取消事件恢复原对话。响铃领取后准入改变时归还提醒领取权，不提前确认或修改 NVS。详细状态表和验证边界见 [设备状态机说明](device_state_machine_2026-10-11.md)。

## 聊天表情职责

`App/desk_companion_expression_model.c` 负责阶段与心情映射、语音就绪条件、触摸后等待下一次唤醒及资源边界校验；LVGL 页面绑定放在 `App/desk_companion_expression.c` 和 `App/private` 私有接口中。心情回调只复制状态，控件统一在现有图形锁内更新，不在网络接收任务中操作屏幕。设备状态机增加 THINKING，表示后端已完成本轮识别、等待模型回复。

`Impl/desk_companion_expression_assets_port_esp32.c` 只封装 Flash 资源映射，接口使用标准类型，原厂分区和映射句柄保持私有。128 像素彩色资源来自 `78/xiaozhi-fonts` 2.0.0，构建时转换后放在独立只读分区。后端心情生成与 Edge TTS 适配独立于 MCU 层。验证与回退见 [聊天表情与语音修复记录](chat_expression_2026-10-12.md)。

网页全局配置经 SDK 的协议回调进入 App 标准 C 配置快照；接收任务只复制，主任务在图形锁内应用并回执。纯 C 模型管理阶段映射及显示规则，LVGL 绑定使用白色背景。后台管理员 API、持久化策略及 MQTT 下发由网关 Expressions 管理，语音服务按每轮回复读取新策略。页面与实机验证见 [网页表情管理](web_expression_management_2026-10-13.md)。

普通启动不执行自检；composition root 初始化 OTA 状态，已有效镜像直接启动 App。OTA 待验证镜像由 App 在联网及语音启动后原子取得 UPDATING 状态，暂停音频并独占硬件执行自检，再确认镜像及上报结果，随后恢复语音。`App/desk_companion_self_test.c` 是标准 C 检查流程，负责状态汇总、重试及总时限，操作通过标准类型的函数契约绑定；`App/desk_companion_self_test_ui.c` 负责 LVGL 进度、简短英文失败提示和表情资源格式检查，详细原因留在串口。`Impl/desk_companion_diagnostics_port_esp32.c` 封装现有 BSP 器件检查、AFE 移植接口、时间和 NVS；ESP-IDF 与 FreeRTOS 句柄不进入公开接口。板载 I2C 地址及采样通道选择保持在 Impl。feed 任务退出后才释放 AFE/麦克风；超时保留引用，不能错误恢复业务。双 6 MiB 应用分区不改变模型、提醒和表情数据地址。结果与独立 NVS 待上传记录由 OTA port 管理，内部栈工作任务在联网后通过 HTTPS 上报；只读查询任务仍不操作 NVS。当前验证见 [OTA 后自检与结果上传](ota_wifi_voice_self_test_2026-10-13.md)。

OTA 的数字版本与 manifest 策略放在标准 C 的 `App/desk_companion_ota_model.c`，LVGL 页面放在 `App/desk_companion_ota_ui.c`。主 App 使用同一设备状态锁原子取得 UPDATING 独占状态，等待音频释放后通过标准类型的 OTA port 下载；下载失败恢复业务。`Impl/desk_companion_ota_port_esp32.c` 私有封装 HTTPS、SHA-256、分区写入、NVS 日志和原厂启动确认/回滚 API。写 Flash 的任务保持内部栈，只读清单查询任务使用 PSRAM 栈且预先缓存身份，不从 PSRAM 栈调用 NVS。版本和资源契约由根 CMake 从配置宏读取后绑定，Impl 不包含 App 头。下载和回滚实测见 [OTA 下载与回滚](ota_download_rollback_2026-10-13.md)。

## 本地提醒职责

`App/desk_companion_reminder_model.c` 是无 RTOS/MCU 依赖的日期和周期模型；`App/desk_companion_reminder.c` 使用现有私有 FreeRTOS 任务绑定串行提交存储，并在提交成功后通知 App。`Impl/desk_companion_reminder_port_esp32.c` 封装 NVS/SNTP/系统时钟，公开接口只含标准类型与项目状态码。

MCP 与中文字库的 Vendor 类型只出现在 `App/private` 框架绑定，不进入提醒业务接口。App 独立响铃任务与小智会话通过播放锁仲裁，调用 Middleware 的单声道 PCM 接口，复用 FIFO、AEC 参考和取消代次；App 不直接操作 I2S 或 MCU 时钟。资源转换脚本、字库授权与验证步骤见 [语音提醒说明](voice_reminders_2026-10-09.md)。
