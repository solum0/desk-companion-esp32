# ESP32-S3 Desk Companion 小智桌面助手

本工程包含 ESP32-S3 终端固件、小智通信网关和配套网页服务，支持语音对话、触控交互、本地提醒和远程音视频监控。

## 仓库结构

| 内容 | 路径 |
| --- | --- |
| ESP32-S3 主机固件 | [main](main/) 与 [components](components/) |
| ESP32-C3 MCP / MQTT 灯控固件 | [firmware/esp32c3_mcp_light](firmware/esp32c3_mcp_light/) |
| 网页前端 | [server/music-library/static](server/music-library/static/) |
| MQTT / WSS 网关 | [gateway](gateway/) |
| 语音扩展、曲库及部署指南 | [server](server/) |
| 桌面助手硬件原理图 | [原理图 PDF](docs/desk-companion-schematic.pdf) |

语音识别、LLM、TTS、用户管理和设备绑定依赖自行部署的 [xiaozhi-esp32-server](https://github.com/xinnan-tech/xiaozhi-esp32-server)。本仓库包含桌面助手的网关、配套网页、曲库后端和语音扩展。网页路由、预览和自托管配置见 [服务端说明](server/README.md)。

## 项目功能

- **语音助手**。说“你好小智”即可唤醒，设备通过小智服务完成语音识别、对话和语音回复。设备端使用 AEC 降低播放回声，回复期间可再次唤醒，打断播放并继续聆听。
- **触控交互与表情**。主界面提供设备状态、音量调节和相机入口。语音就绪后，连续空闲且无触摸 15 秒自动显示表情。表情页随聆听、思考、说话和服务端心情更新，触摸任意位置返回主界面。[表情显示规则](docs/expression_idle_2026-10-14.md)
- **本地闹钟与事件提醒**。可通过语音创建一次性、每日或每周提醒。提醒保存在设备中，联网校时后断网也可按时响铃，屏幕显示中文事件。支持触摸停止、延后或通过唤醒词停止。[语音提醒说明](docs/voice_reminders_2026-10-09.md)
- **相机预览与远程监控**。触摸相机图标可打开本地横屏预览。启用混合通信模式后，网页端可查看实时画面、收听设备声音并通过设备扬声器对讲。[通信网关](gateway/README.md)
- **配网与设备绑定**。首次开机通过 BLE 二维码配置 Wi-Fi，联网后可使用屏幕上的激活码绑定小智服务。设备保存网络配置，后续开机自动连接，运行中断网后自动重连。
- **固件更新与回滚**。设备空闲时通过 HTTPS 下载适用的固件。新镜像首次启动后进行自检，通过后确认版本，失败时回滚并在联网后上报结果。[固件升级说明](docs/ota_wifi_voice_self_test_2026-10-13.md)
- **配套网页服务**。智控台提供表情配置与同步、固件发布及结果查询、曲库管理与试听。绑定独立 ESP32-C3 灯控设备后，可通过小智语音开关灯并查询状态。[表情管理](docs/web_expression_management_2026-10-13.md) · [固件管理](docs/firmware_web_2026-10-13.md) · [音乐库](server/music-library/README.md) · [灯控](docs/mqtt_light_control_2026-10-12.md)
- **开机状态灯**。开机探测 QMI8658A 的 I²C 地址应答，检测通过后，两颗板载 WS2812B 同步显示绿色呼吸灯。[开机灯效说明](docs/gyro_ack_breathing_2026-11-02.md)

## 项目参数

以下参数以当前源码、板卡定义和 `sdkconfig` 为准。会话、监控及后台管理功能需要对应的小智服务和网关配置。

| 项目 | 当前配置 |
| --- | --- |
| 主控与存储 | ESP32-S3-WROOM-1-N16R8，双核，CPU 默认 240 MHz。16 MiB Flash（DIO，80 MHz），8 MiB PSRAM（八线，80 MHz） |
| 软件与固件 | ESP-IDF v5.5.5，LVGL 9.5.0，ESP-SR 2.5.4，`esp_xiaozhi` 0.1.2 本地适配版。固件版本 `1.0.10`，板型标识 `desk_companion_s3` |
| 显示与触摸 | ST7789P3，240 × 320 像素，RGB565，SPI2 40 MHz，32 行 DMA 双缓冲。CST816D 电容触摸，经 I²C0 接入 |
| 摄像头 | OV3660。设备端采集 240 × 320 RGB565，旋转后以 320 × 240 横屏显示。网页监控采集 320 × 240 JPEG，传感器质量参数为 `20` |
| 音频采集与上传 | LMD2718 数字麦克风，I2S0 PDM，16 kHz、16 bit、单声道 PCM。Opus 上传帧长 60 ms，编码目标码率 24 kbit/s |
| 音频播放 | NS4168 数字功放，I2S1，24 kHz、16 bit、单声道 PCM。开播预缓冲 180 ms，最长等待 300 ms |
| 语音与表情 | WakeNet 模型 `wn9_nihaoxiaozhi_tts`，默认麦克风增益 2 倍，60 秒无新回复后回到唤醒待机。内置 21 种 128 × 128 彩色表情 |
| 无线与协议 | 2.4 GHz Wi-Fi STA、BLE NimBLE 安全配网。启动阶段连续连接失败 20 次进入重新配网。混合模式使用 MQTT over TLS 传输控制消息、WSS 传输 Opus 音频，监控 JPEG 使用独立 WSS |
| 本地提醒 | 最多保存 16 条，单次响铃最长 60 秒，触屏延后 10 分钟 |
| 板载外设与接口 | PCA9557 I/O 扩展、AHT20 温湿度传感器、QMI8658A 六轴惯性传感器、2 颗 WS2812B、板载按键、1 位 SDMMC 和 USB Serial/JTAG |
| OTA 与资源分区 | 双 6 MiB 应用槽，唤醒模型 1 MiB，表情资源 2 MiB，提醒 NVS 24 KiB。开机联网后查询更新，默认每 6 小时复查，下载与校验时限 180 秒 |

配置入口见 [板级引脚](main/Impl/private/Desk_Companion_board_pins.h)、[工程配置](sdkconfig.defaults)、[菜单项定义](main/Kconfig.projbuild)、[组件依赖](main/idf_component.yml)、[固件版本](config/firmware_version.h)及[分区表](partitions.csv)。

设备报错、排查结论与修复验证状态见 [2026-10-06 故障记录](docs/device_errors_2026-10-06.md)。

超时设置、I2C 新驱动与本次上板验证见 [2026-10-07 改进记录](docs/improvements_validation_2026-10-07.md)。

板级器件、MCU 外设和 LVGL 平台适配位于 `main/Impl`，App 启动服务位于 `main/App`，文件前缀沿用 `Desk_Companion_`。

启动顺序为：NVS → esp_netif / 默认事件循环 / Wi-Fi 驱动预分配 → I2C0 / PCA9557 / 显示 → BLE 扫码配网或使用已保存凭据启动 STA → 获取 IP（首次配网还等待 BLE 服务关闭）→ 语音初始化 → `esp_xiaozhi_chat_get_info()` → 首次激活 → MCP / 小智初始化与启动。

HTTP 获取配置、激活轮询和会话清理在独立任务执行。断网后释放旧会话，重新获取 IP 后再取配置并启动；相同 IP 的重复事件不会重复创建会话。

## 手机扫码配网和首次激活

1. 使用乐鑫 **ESP BLE Provisioning** App（已安装的 BLE 版可以继续使用）。应用源码和协议见 [官方 Android 项目](https://github.com/espressif/esp-idf-provisioning-android)。
2. 首次开机没有 Wi-Fi 凭据时，屏幕显示 BLE 配网二维码，并广播名为 `PROV_XXXXXX` 的蓝牙设备。
3. 开启手机蓝牙，允许 App 请求的相机、附近设备/定位权限，使用 App 内的扫码功能连接设备，选择 **2.4 GHz** 路由器并填写密码。普通相机扫码不代替 App 的配网协议。
4. 凭据保存在 NVS；密码错误或找不到 AP 时，在 App 中重新提交。配网完成后关闭 BLE 服务，后续开机自动连接已保存网络。开机连接连续失败 20 次后，自动显示 BLE 配网二维码；失败次数按实际连接尝试统计，不按 5 秒定时器统计。上限可在 `Desk Companion Startup → Startup Wi-Fi failures before BLE provisioning` 修改。
5. 自动重新配网会先在 NVS 备份旧配置，新配置获取 IP 后才删除备份；配网未成功就停止或断电，下次启动恢复旧配置。普通运行中断网仍持续重连，不自动启动 BLE；语音只在获取 IP 且 BLE 关闭后启动。
6. 获取云端信息后，若返回 `activation.code`，屏幕和串口显示激活码。在你的服务器控制台添加/绑定设备，设备每 10 秒重新获取信息，直到可以启动会话。

显示不可用时，将串口日志中 `QR fallback:` 后的完整链接粘贴到电脑浏览器，用 App 扫描生成的二维码。二维码包含 BLE 设备名、`transport: "ble"`、每次配网随机生成的 PoP 和 `security: 1`；路由器密码经官方 Security 1 会话传送，不打印到应用日志。切换固件后请扫描新二维码。

更换路由器时，可临时启用 `menuconfig → Desk Companion Startup → Clear saved Wi-Fi and provision on every boot`，重新编译烧录并扫码。成功后关闭该选项并重新编译；这个选项只重置 Wi-Fi 凭据，保留小智 UUID/云端信息。

开机失败自动配网已通过 ESP32-S3 编译、分区大小检查和 15 项主机模拟验证（使用实际网络模块，模拟 Wi-Fi、NVS 和任务接口），覆盖第 19/20 次边界、计数清零、配网中断恢复、BLE 启动失败重试及任务清理。真实路由器断电、密码错误、手机重新配网和配网中设备断电仍需上板验证。

## 依赖与构建

在已激活 ESP-IDF v5.5.5 的终端进入仓库根目录：

```sh
python -m pip install -r tools/requirements-expression.txt
idf.py set-target esp32s3
idf.py menuconfig
idf.py build
idf.py -p PORT flash monitor
```

烧录前将 `PORT` 替换为设备的串口，并在 `Xiaozhi Assistant → Default OTA URL` 中配置自有网关。仓库默认使用保留域名 `gateway.example.invalid`。

依赖声明位于 `main/idf_component.yml`，构建时由组件管理器根据版本锁下载依赖，实际锁文件保存在构建目录。小智组件说明见 [ESP Component Registry](https://components.espressif.com/components/espressif/esp_xiaozhi/versions/0.1.2/readme)。

LVGL 固定使用 9.5.0，显示端口使用 `espressif/esp_lvgl_port` 2.7.2。升级验证见 [LVGL 9.5 升级记录](docs/lvgl_upgrade_2026-10-12.md)。

聊天表情使用 `78/xiaozhi-fonts` 2.0.0 的彩色 Noto Emoji，后端生成并下发聊天心情，表情资源存放在独立分区。首次构建需在 ESP-IDF Python 环境执行 `python -m pip install -r tools/requirements-expression.txt`，之后 `idf.py flash` 自动写入资源包。实现、实机验证及 Edge TTS 403 修复见 [聊天表情与语音修复记录](docs/chat_expression_2026-10-12.md)。

项目内 `components/espressif__esp_xiaozhi` 基于 0.1.2，通过 `override_path` 固定使用本地副本。WebSocket 显式设置 `network_timeout_ms=10000`，保留原默认等待时间；重连间隔仍为 5000 ms。这样修改不会因重新下载托管组件而丢失。

`components/esp-idf-lib__i2cdev` 同样固定为 2.1.2，保留原工作区已有的 CMake 适配，其通信实现保持上游代码。

I2C0 已统一迁移到 `driver/i2c_master.h`：关闭 `CONFIG_I2CDEV_USE_LEGACY_DRIVER`，摄像头启用 `CONFIG_SCCB_HARDWARE_I2C_DRIVER_NEW`，触摸以 100 kHz 复用 PCA9557 建立的总线。已有 `sdkconfig` 也需同步这些设置；若重新启用旧驱动，板级编译检查会阻止构建。

固件版本由 `config/firmware_version.h` 的 `DESK_FIRMWARE_VERSION` 宏控制，格式为 `主版本.次版本.修订版本`；每次发布递增版本，不允许同版本替换镜像。构建提交号另行记录在 `desk_ota_port` 启动日志中。发布前先提交源码、配置及 `dependencies.lock`，再执行 `idf.py reconfigure build`。未跟踪的源码也应先纳入提交；正式发布工具会拒绝未提交的源码，实机验证使用显式 `--development` 和设备范围。

服务器地址使用 `menuconfig → Xiaozhi Assistant → Default OTA URL`（`CONFIG_XIAOZHI_OTA_URL`）；填入你的服务地址。Wi-Fi 密码由手机提供，不需要写入源码或 menuconfig。`sdkconfig.defaults` 已启用蓝牙控制器、NimBLE、LVGL QR 和配网 Security 1；已有配置若手动禁用过，请在 menuconfig 中重新启用。

麦克风通过 I2S0 PDM 采集，NS4168 通过 I2S1 播放，两路时钟独立。BSP 按采样时刻将 24 kHz 播放参考重采样到 16 kHz 并送入 AFE。

联网和激活完成后交换 `hello`，日志出现 `Audio channel ready`，屏幕显示 `Ready / Say Ni Hao Xiao Zhi`。说“你好小智”后启动自动聆听，由服务端 VAD 判断一句话结束。ESP-SR AFE 持续处理单麦克风和软件播放参考，启用本地 AEC；回答期间暂停麦克风上传，保留唤醒检测。此时再次说“你好小智”会立即静音并清除播放队列/I2S DMA，向服务器发送唤醒原因的 abort 后重新聆听。正常回答结束仍等待 I2S 尾音排空。默认 60 秒没有新回答返回唤醒待机（`Desk Companion Startup → Return to wake-word standby`）。软件接入已完成，实际回声抑制和打断成功率需上板验证，详见 [AEC 与唤醒打断验证说明](docs/voice_aec_interruption_2026-10-08.md)。

`Desk Companion Startup → Microphone PCM gain multiplier` 默认 2，增益采用饱和处理。识别困难时先根据实际距离和麦克风采样检查增益；不要把采样率或声道改成与硬件接口不一致的值。文本识别与回答打印在串口，屏幕显示对话状态。

依赖固定为 `esp_audio_codec` 2.6.2、`esp-sr` 2.5.4；模型为 `wn9_nihaoxiaozhi_tts`。应用分区使用双 6 MiB OTA 槽，模型分区为 1 MiB，适用于当前 16 MiB Flash / 8 MiB PSRAM 板卡。首次部署或从旧 factory + 双 4 MiB 布局迁移时，备份后使用串口完整部署分区表、otadata、应用和资源；`idf.py -p COMx flash monitor` 会写入这些构建产物。布局和资源已部署后，调试固件可只写应用。NVS 仍位于 `0x9000`，模型、提醒和表情分区地址保持原样；不要执行 erase-flash。

普通开机跳过自检，仅 OTA 新镜像首次启动执行：连接 Wi-Fi → 启动语音 → 自检 → 确认固件 → 上传结果。自检期间短暂独占音频与摄像头，通过后恢复语音，不显示独立自检成功页；OTA 结果页保留。失败显示简短英文，例如 `Camera error`，保存失败原因并回滚上一有效镜像。结果上传失败保存在 NVS，联网后重试；后端记录成功状态与版本。检查范围见 [自检验证](docs/boot_self_test_2026-10-13.md)，当前启动及上报机制见 [OTA 后自检与结果上传](docs/ota_wifi_voice_self_test_2026-10-13.md)。

当前使用 `AFE_TYPE_FD` / `AEC_MODE_FD_LOW_COST` 和 `DET_MODE_95`，单麦克风 + 播放参考按 `MR` 交织送入 AFE。参考来自 I2S1 的 `on_sent`，在 IDF 清零 DMA 前复制实际输出；I2S0 的 `on_recv` 同时保存采集 PCM、完成时间与序号。按单调时钟对齐两个端口，每次仅等待最多 20 ms 的参考完成事件；`Desk Companion Startup → AEC playback reference delay (ms)` 默认 0，上板测量后可调整。模式切换经 AFE 控制检测，不直接调用 WakeNet `clean()`，模型只在所有音频任务停止后销毁；待机恢复保留 300 ms 尾音屏蔽。实现参考 [ESP-SR AFE](https://docs.espressif.com/projects/esp-sr/en/latest/esp32s3/audio_front_end/README.html) 和 [小智 AFE 音频引擎](https://github.com/78/xiaozhi-esp32/blob/main/main/audio/engines/afe_audio_engine.cc)。

TLS 使用 `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y` 将动态分配放到 PSRAM，避免音频任务启动后内部 RAM 不足导致 `mbedtls_ssl_setup -0x7F00`（分配失败）。保持默认 TLS 接收片段容量和证书校验。`desk_memory` 在音频启动、OTA 请求前/失败后和音频通道就绪时记录内部 RAM 与 PSRAM 的剩余容量及最大连续块，单位为字节；此修复需重新编译、烧录，不能通过服务端绑定解决。

Wi-Fi 静态 RX/TX 缓冲仍需要内部 DMA RAM，`CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y` 不能迁移它们。驱动在显示和语音之前初始化；静态 RX/TX 数量设为 6/8，RX BA 窗口为 6，相比原先 10/16 约节省 19 KB 常驻内存（峰值吞吐量可能下降）。首次配网完成并关闭 BLE 后才启动语音，避免音频资源与配网控制器同时分配。`desk_network` 在 Wi-Fi 初始化前后、BLE 启动前和失败时记录内部 RAM/DMA 剩余量及最大连续块，供上板核对。已有 `sdkconfig` 也已同步缓冲配置，直接重新编译即可。

播放参考小智的独立解码/输出设计，`voice_decode` 从网络 Opus 队列解码到 2 帧 PCM 队列，`voice_play` 将 PCM 写入 I2S。PCM 队列满时解码等待，回答取消时清空两级队列并拦截旧音频和结束标记。扬声器 DMA 使用 6 × 360 样本，24 kHz 下名义容量为 90 ms。BSP 将 15 ms 播放参考按时间拼接为麦克风的 10 ms 窗口。[小智播放设计对照](docs/xiaozhi_playback_comparison_2026-10-08.md)

采集、AFE 结果处理/Opus 编码、输出、Opus 解码、上传任务栈分别为 24 KB/24 KB/8 KB/16 KB/8 KB，通过 `xTaskCreatePinnedToCoreWithCaps()` 显式放在 PSRAM，优先级分别为 8/7/6/5/4。采集、处理、上传保留 CPU1 绑定，输出与解码不绑定核心，TCB 仍在内部 RAM；结束后由控制任务用 `vTaskDeleteWithCaps()` 成对释放，失败回滚也走相同路径。AFE 内部任务由 ESP-SR 管理，优先级为 7。网络上传通过 8 帧有界队列独立执行，不阻塞 AFE 消费；模式切换丢弃旧聆听帧，上传拥塞结束当前聆听。Flash/NVS、模型初始化、HTTP 配置和激活仍在内部栈的启动任务执行，音频任务不得新增 Flash/NVS 写入。日志 `Audio task created: ... core=... (PSRAM)` 与 `Voice ready` 用于验证启动；失败时输出具体阶段和回滚前的内存快照。ESP-SR 2.5.4 的 AFE 连带链接 NSNet3 大块 BSS，项目用 Impl 链接片段将该库的算法 BSS 定向放入 PSRAM；DMA 与 ISR 队列/参考历史仍使用内部 RAM。

普通 `malloc()` 的内部 RAM 优先阈值设为 0（`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0`），让小型 JSON、UI 等普通对象也优先使用 PSRAM，避免双 TLS 通道连通后 MCP 工具发现的临时分配耗尽内部 DMA RAM。明确要求内部 RAM/DMA 的分配仍由 capability 约束。屏幕两份 32 行 DMA 缓冲共占 30,720 字节内部 RAM。两份提醒快照由 App 链接片段放到 PSRAM，存储任务仍使用内部栈。实机故障与验证记录见 [2026-10-09 内存修复](docs/memory_tls_fix_2026-10-09.md)。音频任务采用 PSRAM 栈也参考了 [乐鑫 esp-gmf AFE 管理器](https://github.com/espressif/esp-gmf/blob/main/elements/gmf_ai_audio/src/esp_gmf_afe_manager.c)，并按本项目的停止/回滚流程配套释放。

激活码绑定由用户在自建服务器完成。若服务器要求 `activation.challenge` 的硬件签名/单独激活接口，当前组件仅解析该字段，工程会提示并等待；需要按服务器契约补充激活适配。符合本机板型、资源版本和 HTTPS 来源的新版固件会在语音对话结束、回到唤醒待机后下载；相机、监控、响铃和配网期间延后。

启动时会确保小智 Client-Id（UUID）已持久化，并打印 `desk_identity: Xiaozhi identity`，供核对设备身份。该适配修复当前 SDK 首次启动发送空 Client-Id 的问题：服务端可能用 MAC 代替空 Client-Id 签发 token，随后拒绝仍发送空 Client-Id 的 WebSocket。更新固件使用普通 `flash`，保留 NVS 和现有绑定；不要为此执行 `erase-flash`。

硬件引脚位于 `main/Impl/private/Desk_Companion_board_pins.h`，结构和接口边界见 [实现层说明](docs/architecture.md)。编译产物统一放在 `build/`；刷机端口请替换为实际 USB Serial/JTAG 端口。

默认关闭 `CONFIG_DESK_COMPANION_CAMERA_AUTO_OPEN`，开机进入 LVGL 状态主界面，通过相机图标手动打开 OV3660 全屏预览。相机页将屏幕切换为 320×240 横屏；OV3660 直接输出 240×320 RGB565，预览将完整帧逆时针旋转 90° 后一一对应显示，不在 App 中裁剪或放大。传感器使用居中的 3:4 取景窗口。退出相机后恢复竖屏，画面右上角保留悬浮返回键。独立 LVGL 活动页面返回后恢复后台更新的状态页。音频默认自动启用，TLS 连接与音频通道 hello 完成后才启动麦克风、AFE 和播放任务，断线时停止，重连握手完成后恢复；页面不显示音频开关。进入相机自动停止音频，退出并释放相机资源后，在线则恢复音频，离线则等待重新握手。音频控制、相机采集和网络会话由独立任务并发处理，前后台显示缓冲让图像转换不占图形锁，取帧由驱动帧队列唤醒。实际提交帧率、初始化及首帧耗时记入日志；提醒到点优先退出相机。

本地预览的 OV3660 XCLK 为 20 MHz，SYSCLK/PCLK 为 36.25/18.125 MHz，相机 DMA 缓冲上限为 16 KiB，驱动与预览任务绑定 CPU1。采集、监控和 LCD 分段诊断默认关闭。各实验配置的帧率及验证条件见 [监控修复记录](docs/web_monitor_fix_2026-10-11.md)、[相机接收与时钟调试](docs/camera_rx_tuning_2026-10-10.md)和[预览流水线调试](docs/camera_pipeline_tuning_2026-10-10.md)。

MQTT 消息 + WebSocket 音频混合模式及独立通信网关见 [网关部署与协议说明](gateway/README.md)。
监控时 JPEG 与双向 Opus 已使用两条并行 WSS，视频连接按监控生命周期开启/释放，见 [双 WSS 实测记录](docs/monitor_dual_wss_2026-10-12.md)。
视频发送使用 5 秒有界等待，后端通过只保留最新待发 JPEG 的独立任务隔离网页背压；210 秒双向监控及重新开启验证见 [上传超时修复记录](docs/monitor_timeout_fix_2026-10-12.md)。
只有 OTA 显式返回 `transport_mode: "mqtt_websocket"` 才启用双通道。
OTA 地址格式为 `https://gateway.example.invalid:9443/xiaozhi/hybrid/ota/`；部署后用自有域名替换示例值，并确认设备可访问 TCP 9443、8884。

验证：ESP32-S3 编译及分区大小检查通过；云端测试完成真实 Opus 上传、腾讯 ASR 识别、DeepSeek 回复和 EdgeTTS 音频返回，并验证回复可解码为 16 kHz 单声道。麦克风实采、本地唤醒准确率、功放音量和整机连续对话仍需烧录后上板验证。

### 本地语音闹钟与事件提醒

已接入设备 MCP 工具，支持一次性、每日和每周提醒；规则写入独立 NVS，到点使用指定 PCM 铃声并显示中文事件。默认响铃最多 60 秒，可触摸停止、延后 10 分钟或说“你好小智”停止并进入对话。联网校时后断网仍能提醒，完全断电重启后需重新校时。首次使用须完整烧录新增分区表；实现和上板验证步骤见 [语音提醒说明](docs/voice_reminders_2026-10-09.md)。

MCP SDK 2.0.1 使用项目内固定版本，修复可选参数默认值解析；小智同步适配层转换后端复用的请求 ID，响应恢复原始 ID。定位、回归与实机记录见 [MCP 兼容修复](docs/mcp_compat_fix_2026-10-09.md)。

智控台的“表情管理”支持预览表情、配置心情白名单和各语音阶段表情。保存后同步在线设备，收到应用回执后显示已确认。当前固件按空闲及触摸计时规则进入表情页。[网页表情管理](docs/web_expression_management_2026-10-13.md) · [表情显示规则](docs/expression_idle_2026-10-14.md)

## 许可证

本项目原创代码、文档和硬件原理图采用 [MIT](LICENSE) 许可证。[第三方组件和资源](THIRD_PARTY_NOTICES.md) 保留各自许可。
