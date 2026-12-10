# 双 TLS 通道与 MCP 工具发现的内部 RAM 修复

2026-10-09，在 <PORT> 的 ESP32-S3（16 MB Flash / 8 MB PSRAM）上调试。普通烧录只更新 factory 应用，不擦除 NVS、提醒分区或模型；保留现有设备身份。

## 故障与定位

原固件音频就绪后内部空闲约 29.7 KB，最大连续块 13.8 KB。MQTT/WSS 连接期间出现 `wifi:mem fail`、`esp-aes: Failed to allocate memory` 与 TLS 写失败，随后反复释放并重建会话。

仅启用 TLS PSRAM 分配仍不够：硬件 AES 的 DMA 暂存缓冲、网络任务栈与 Wi-Fi 数据需要内部内存；原 `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=1024` 又让大量小型 JSON/UI 对象优先占用内部 RAM。

第一轮迁移提醒快照并缩小屏幕缓冲后，双通道能够连接，但 `tools/list` 返回时仍可复现 AES 分配失败。音频通道就绪时内部空闲约 17.1 KB、DMA 空闲约 9.3 KB，不能承受工具列表临时对象峰值。这一轮未作为最终修复结论。

## 最终改动

- `main/App/desk_companion_reminder_memory.lf` 将 `s_store` 与 `s_work` 定向放入外部 BSS。每份 0xc08 字节，共 6160 字节；仅用于任务快照，不迁移 ISR、DMA、互斥控制对象或 NVS 任务栈。`main/CMakeLists.txt` 绑定链接片段。
- `Desk_Companion_graphics_esp32.c` 将 LCD 单缓冲由 40 行减至 20 行，内部 DMA 占用从 19200 降至 9600 字节。保持 RGB565、单缓冲及原 SPI 配置。当前 LVGL 9 端口未实现 `trans_size`，因此没有采用只修改 PSRAM 标志的隐式 DMA 搬运方案。
- `sdkconfig` 和 `sdkconfig.defaults` 将普通 malloc 内部优先阈值设为 0。普通非零分配优先进入 PSRAM；显式 `MALLOC_CAP_INTERNAL` / `MALLOC_CAP_DMA` 分配仍使用内部内存。TLS 证书校验、接收片段容量及硬件 AES 保持启用。
- memory port 日志增加 DMA 空闲与最大连续块。分配失败钩子仅写入原子诊断字段；App 的 `chat_error` 阶段在普通任务中报告次数、请求大小和 capability。
- 串口采集工具支持 `--seconds` 到时关闭端口，并遮盖 HTTP Authorization 行与协议 token。

## 编译与烧录

ESP-IDF 5.5.5 / ESP32-S3 构建及分区检查通过。包含后续 MCP 与字体回调修复的最终应用大小 4040336 字节，4 MiB 分区余量 0x25970（约 4%）。当前工作区本来已有未提交修改，保留 `a91f8f1-dirty` 版本标记，不伪装发布提交。

最终应用 SHA256：

```text
330687a515e273ba466872463d8d92b25104550f89725df23065cc4c9b0ab9fd
```

烧录命令写入 0x10000 的应用区，esptool 校验成功：

```powershell
python -m esptool --chip esp32s3 -p <PORT> -b 460800 --before default_reset --after hard_reset write_flash --flash_mode dio --flash_size 16MB --flash_freq 80m 0x10000 build/esp32_xiaozhi_ai.bin
```

## 当前实机证据

| 阶段 | 原固件内部 free / largest | 最终固件内部 free / largest |
|---|---:|---:|
| voice_ready | 29675 / 13824 | 65647 / 31744 |
| audio_channel_ready | 原固件握手阶段失败 | 45871 / 31744 |

最终固件在音频通道就绪时 DMA free / largest 为 38083 / 31744；已看到联网、校时、双通道就绪、MCP initialize 与 tools/list；测试观察未出现 AES/Wi-Fi 内存错误。

原始复现日志：`build/memory_baseline_2026-10-09.log`；第一轮仍失败的日志：`build/memory_fixed_2026-10-09.log`；最终启动与语音测试日志：`build/memory_fixed_final_2026-10-09.log`。构建和烧录日志分别为 `memory_fix_build_2026-10-09.log` 与 `memory_fix_flash_2026-10-09.log`。

提醒模型、实际服务提交/发布测试以及现有音频主机测试通过，覆盖日期/周期、保存失败重试、单次领取、PCM/FIFO、取消、音量与预缓冲。串口凭据遮盖检查通过。

第二轮语音测试确认唤醒、识别和 TTS，但发现后端复用请求 ID 与 SDK 可选参数解析的兼容故障，提醒未创建，详见 [MCP 兼容修复](mcp_compat_fix_2026-10-09.md)。第三轮成功创建提醒并在约 30 秒后触发，随后中文字体回调导致 LVGL 崩溃，另外修复。

第四轮成功识别“30秒后提醒我喝水”，接收设置后约 30.3 秒报告提醒 2 响铃，随后触摸停止并保存结束状态，返回待机，无字体崩溃。详见 [字体修复与最终实机证据](reminder_font_fix_2026-10-09.md)。最终日志为 `build/font_fixed_voice_2026-10-09.log`，构建与烧录日志为 `font_fix_build_2026-10-09.log`、`font_fix_flash_2026-10-09.log`。本轮首次唤醒发生一次 WSS 上传超时并自动恢复，内部 RAM 与连续块充足，未看到 AES/Wi-Fi 分配失败；本记录不将所有网络错误归为内存问题。

用户确认：“成功了，已收到提醒”。本次修复与烧录闭环完成，串口监控结束后释放 <PORT>。
