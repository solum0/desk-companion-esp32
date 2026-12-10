# 开机自检与 OTA 前置诊断

日期：2026-10-13。目标：ESP32-S3-WROOM-1-N16R8，<PORT>，ESP-IDF 5.5.5。

## 行为

每次开机默认执行自检，配置为 `CONFIG_DESK_COMPANION_SELF_TEST_ON_BOOT=y`。板级与显示初始化后启动独立本地检查，结束后才启动 App 业务和 Wi-Fi 连接。自检不依赖云端、激活、ASR、MQTT 或 WebSocket。

检查期间屏幕显示简单进度条。全部通过后立即释放诊断页面并进入正常使用，不显示成功结果页、不额外等待。失败页面仅显示 `Self-test failed` 和简短英文，例如 `Camera error`；多项失败逐行列出。普通失败显示 15 秒后继续启动，当前阶段不执行 OTA 回滚。任务未安全退出时保留失败页面、保留被引用资源并阻止业务启动。

详细原因、项目状态码和尝试次数保留在串口；`SELF_TEST_RESULT` 汇总结果，`SELF_TEST_CODES` 使用以下稳定编号。

| 代码 | 屏幕提示 | 检查范围 |
|---|---|---|
| E01 | Display error | 显示初始化、SPI 提交和 DMA 完成 |
| E02 | I2C error | PCA9557 0x19、CST816D 0x15、AHT20 0x38、QMI8658A 0x6b 地址应答 |
| E03 | Camera error | OV3660 PID、初始化及连续 3 帧 240×320 RGB565 图像长度 |
| E04 | Mic error | 100 帧 16 kHz PCM、采集超时与 DMA 序号连续性 |
| E05 | Voice engine error | 唤醒模型加载、实际麦克风输入及 20 块 AFE 处理输出 |
| E06 | Speaker error | 功放控制、I2S 初始化和静音 PCM 写入 |
| E07 | Assets error | 21 种表情资源的格式、名称和数据边界 |
| E08 | Storage error | 独立 scratch 键写入/提交/读回/清理，以及提醒 NVS 分区初始化 |

单项可恢复 I/O 故障最多尝试两次，间隔 150 ms；总流程检查时限 45 秒。底层 I/O 自身须有界，不能通过强制删除工作任务来伪造超时恢复。AFE feed 任务确认退出后才销毁 AFE 和麦克风。

I2C 诊断不表示器件所有功能均已验证；LCD 刷新完成不等于物理像素逐个正常。环境安静、没有触发唤醒词、不存在人声均不会直接判为麦克风故障。PCM/AFE 链路验证与真实拾音、唤醒准确率不同；真实拾音和扬声器实际发声仍需经过标定的声学测试。显示本身或其复位控制器损坏时，屏幕可能无法显示，串口仍保留诊断原因。

## 分区迁移

原固件 4,187,312 字节，初次诊断构建达到 4,194,576 字节，超过原 4 MiB 应用分区。已采用双 6 MiB 槽：`ota_0` 位于 `0x10000`，`ota_1` 位于 `0x610000`，移除原 factory。应用区总占用仍是 12 MiB。最终精简固件 4,194,272 字节，在原 4 MiB 中仅剩 32 字节，继续使用双 6 MiB 为后续 OTA 实现预留空间。

所有数据分区的地址与大小已和实机备份逐项对照：模型 `0xc11000`、提醒 `0xd11000`、表情 `0xd17000`，以及 NVS、otadata、phy_init、nvs_key 均保持原样。

迁移仅通过串口写入分区表、初始 otadata 和应用；未擦除整片 Flash，未重写模型或表情资源。后续验证仅写入 `0x10000` 应用。此阶段没有启用 bootloader 回滚或 OTA 下载。

## 验证证据

- `tools/test_self_test_host.py` 编译实际标准 C 流程，覆盖成功、暂时/永久故障、两次尝试、进度汇总、45 秒时限、未退出任务的保护、时钟回绕、错误码/英文提示汇总及小缓冲边界。
- `tools/test_lcd_flush_host.py` 编译实际显示回调，覆盖 DMA 与等待顺序、横竖屏分块、失败恢复、完成计数和错误计数。
- `tools/test_expression_host.py` 验证现有 21 种表情资源及边界；自检复用相同资源解析器。
- 首轮实机 8 项通过：OV3660 3 帧有效；麦克风 100 帧、0 丢帧，原始 PCM 范围 -11357～4550；AFE 输出 20 块。检查在启动后约 1.7～5.2 秒完成。
- 模拟缺失摄像头的独立构建明确打印 `SIMULATED_CAMERA_FAILURE`，摄像头项目两次尝试失败，其余检查完成；随后正常恢复语音服务。该测试不代表拔掉了真实摄像头。
- 已从实际 LCD 提交的 RGB565 缓冲导出诊断页面，核对布局；截图仅用于开发验证，最终构建关闭串口截图导出和故障模拟。
- 最终简洁失败页实机截图为 `output/self_test_2026-10-13/screen.failure-english.png`，只显示 `Self-test failed` 和 `Camera error`；对应模拟日志为 `serial.english-demo.log`，结果为 8 项完成、1 项失败、E03，随后语音服务恢复。此前列表/错误码页面截图仅保留为开发过程归档。
- 最终日常固件已重新烧录并通过哈希校验。`serial.final.log` 记录真实硬件模式、8 项通过、麦克风 100 帧/0 丢帧和 AFE 20 块输出；自检在启动后 1,653～4,490 ms 完成，4,491 ms 即返回正常启动，无成功页停留，18,968 ms 恢复语音并进入 idle。最终故障模拟与截图开关均关闭，核验摘要为 `verification.final.json`。
- 最终应用 SHA-256：`43abb78ccf3272edcda17a4f749066f0e46d23adeffbf29e136742bee4e3403e`。

## 开发验证开关

以下 CMake 开关只影响诊断源码，不修改全局 sdkconfig：

```powershell
idf.py -D DESK_SELF_TEST_SCREEN_CAPTURE=ON -D DESK_SELF_TEST_CAMERA_FAILURE_DEMO=ON build
```

诊断镜像只用于验证失败页，日志与归档名称明确标记 demo。恢复日常构建：

```powershell
idf.py -D DESK_SELF_TEST_SCREEN_CAPTURE=OFF -D DESK_SELF_TEST_CAMERA_FAILURE_DEMO=OFF build
```

`CONFIG_DESK_COMPANION_SELF_TEST_INJECT_CAMERA_FAILURE` 同样须关闭。正常固件只做真实硬件检查，不输出 framebuffer 数据。

## 归档与回退

证据位于 `output/self_test_2026-10-13/`。原板上完整 16 MiB Flash 已保存为 `device-flash.before.bin`，SHA-256 为 `ed9d0beed3376380a07f399e031ddf96ffaff6bce2d1ae69674a129568503345`。另有原分区表、原 4 MiB 应用、配置快照、构建/烧录日志、串口日志及屏幕截图。

整体回退需使用与原应用匹配的原分区表和 otadata，不能把旧应用单独写回后假定仍在原 factory 布局。完整 Flash 备份包含设备原始设置，应只用于本机恢复。

后续 OTA 实现应复用此检查结果，在新镜像待验证时全部必检项通过后再确认有效；失败则保存原因并回滚。普通每次开机自检与 OTA 首次启动确认需要分开管理。
