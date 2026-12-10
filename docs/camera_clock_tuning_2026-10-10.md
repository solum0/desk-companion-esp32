# OV3660 时钟、DMA 与显示缓冲调试

## 基线与本轮范围

基线为 ESP32-S3 / ESP-IDF 5.5.5 / esp32-camera 2.1.7，RGB565 QVGA，20 MHz XCLK，SYSCLK/PCLK=20/10 MHz，HTS/VTS=2300/783，三个 PSRAM 帧缓冲和内部 DMA 复制路径。先前独立采集约 10.8–11.1 fps，正常预览约 10 fps。此前 40/20 MHz 能出帧，但出现过 EOF 队列溢出和异常帧长度；40/10 MHz 曾连续取帧超时。

本轮首先保持分辨率、读出窗口、显示配置、自动曝光和白平衡不变，仅比较中间时钟档位。先测试 30/15 MHz 与 8 KB 相机 DMA 配置，不把理论值当作实测结果。

| 实测配置 | 独立采集 | 预览提交窗口均值 | 整段监测 EOF / VSYNC / 帧长度异常 |
| --- | --- | --- | --- |
| 30/15 MHz，8 KB DMA，单显示缓冲，CPU0（240 秒） | 16.5 fps | 9.678 fps | 1 / 0 / 0 |
| 30/15 MHz，16 KB DMA，单显示缓冲，CPU0（180 秒） | 16.6 fps | 9.717 fps | 0 / 1 / 1 |
| 30/15 MHz，16 KB DMA，双显示缓冲，CPU0（180 秒） | 16.5 fps | 13.541 fps | 0 / 1 / 2 |
| 30/15 MHz，16 KB DMA，双显示缓冲，CPU1（180 秒） | 16.6 fps | 14.032 fps | 0 / 0 / 0 |

这些是逐轮有限时间测试，光照和联网负载未严格控制；窗口均值受日志精度限制。新图像提交速率不等于独立测得的 LCD 整帧刷新完成速率。

## 代码与配置

`main/Impl/Desk_Companion_ov3660.c` 仍通过公开的 `sensor->set_pll()` 设置时钟，不修改托管组件。`main/Kconfig.projbuild` 在原有快速时钟开关下面新增档位选择：

| 档位 | multiplier / pre_div 编码 / seld5 | 驱动计算 VCO | SYSCLK / PCLK | 相同 HTS/VTS 下估算采集速率 |
| --- | --- | --- | --- | --- |
| 原厂默认 | 8 / 0 / 2 | 160 MHz | 20 / 10 MHz | 11.1 fps |
| 中间档位 25 | 20 / 2 / 2 | 200 MHz | 25 / 12.5 MHz | 13.9 fps |
| 中间档位 30 | 24 / 2 / 2 | 240 MHz | 30 / 15 MHz | 16.7 fps |
| 原有快速档位 40 | 8 / 0 / 0 | 160 MHz | 40 / 20 MHz | 22.2 fps |

其余参数保持 bypass=0、sys_div=1、root_2x=0、pclk_manual=1、pclk_div=4。中间档位 pre_div 编码 2 表示 ÷2，将 PLL 参考输入降为 10 MHz；原厂默认和已有 40 MHz 档位保留原实现。三个快速档位维持 SYSCLK:PCLK=2:1。Kconfig 选择项仍默认原有 40/20 MHz，以保持旧快速配置的行为；本工程 `sdkconfig.defaults` 显式选择本轮验证的 30/15 MHz。前四轮通过本地 `sdkconfig` 打开诊断，最终日常版关闭诊断。

初始化和超时回退时更新日志中的配置时钟。诊断新增 PLL、PCLK 分频、PSRAM DMA 模式、曝光和防频闪相关寄存器读回，区分配置值与实际读回。前四轮没有写入曝光或防频闪寄存器；日常版补充与新时序对应的防频闪步长，见后文。

## 开源与原厂依据

- [乐鑫 v2.1.7 OV3660 驱动](https://github.com/espressif/esp32-camera/blob/v2.1.7/sensors/ov3660.c)：核对 `calc_sysclk()`、QVGA 默认 PLL 和公开设置接口。
- [OV3660 原厂数据手册，Seeed 镜像](https://files.seeedstudio.com/wiki/SeeedStudio-XIAO-ESP32S3/res/OV3660_datasheet.pdf#page=39)：§2.9.1 给出的输入时钟范围为 6–27 MHz，VCO 范围为 150–500 MHz，PLL 框图还标出参考输入 4–13.5 MHz。本轮中间档位的计算值处于这些范围；仍须实机验证输出稳定性。
- [PhotoBooth ESP32-S3 相机代码](https://github.com/ubairrr/PhotoBooth_ESP32-S3/blob/master/src/hal/camera.cpp)：参考 RGB565、QVGA、PSRAM 帧及竖屏裁剪思路。它同时修改窗口、输出尺寸和白平衡，未照搬这些参数。代码中的 40 ms 提交节流不能证明实际采集或屏幕刷新达到 25 fps。
- [乐鑫 CameraWebServer](https://github.com/espressif/arduino-esp32/blob/master/libraries/ESP32/examples/Camera/CameraWebServer/CameraWebServer.ino)：参考 S3 RGB 模式的多帧配置。

## 验证与操作

主机检查已覆盖默认、25、30、40 MHz 四种编译配置，检查 PLL 计算、VCO 范围、取帧超时后完整重建回退、初始化失败清理、关闭后重新打开、诊断取消和帧归还。它不模拟真实 DMA、曝光或图像质量。逐像素转换检查及 50 轮相机生命周期回归、60 轮音频控制回归通过。

实机打开相机后先预热 2 秒，再测量约 30 秒；屏幕显示测量提示，结束后自动进入预览。需要在固定光照下记录独立采集有效速率、时间戳间隔、错误帧/超时、EOF/VSYNC 溢出和正常预览耗时，并由用户确认颜色、视野及横条。退出后检查音频恢复。

本轮构建、串口日志、统计和原始配置备份保存在 `output/ov3660_tuning_2026-10-10_01/`。以下结果按每轮真实烧录的配置分别记录。

第一版 `build_clock30_dma8.log` / `flash_clock30_dma8.log` 使用 pre_div=0，写入和哈希校验成功后发现未覆盖框图中的 PLL 参考输入约束，因此不将该版本作为本轮测试结果。随后修订为 pre_div=2，构建及烧录日志使用 `clock30_pre2_dma8` 名称，以免混淆。

## 第一轮：30/15 MHz、8 KB DMA、原单显示缓冲

修订版完整编译、应用分区大小检查与应用烧录哈希校验通过。ELF SHA256 前缀为 `52f60d29d4`。监测 240 秒，用户手动打开及关闭相机。

- PLL 读回为 `303a=00 303b=18 303c=11 303d=22 3824=04 460c=22`，与 24 倍频、÷2 预分频、seld5=÷2 及手动 PCLK ÷4 匹配。
- 内部窗口、binning、缩放及输出尺寸保持基线配置；HTS/VTS 仍为 2300/783，DVP 输出仍为 320×240。
- 独立采集 498 帧，首末交付间隔 30,015 ms，日志截断到一位小数为 **16.5 fps**；正常时间戳间隔约 60 ms，最长 240,181 µs。错误长度/尺寸、取帧失败、非递增时间戳均为 0。
- 启动后 50,152–154,023 ms 的 102 个正常预览统计窗口为 **9.5–9.8 fps**，窗口均值约 **9.678 fps**；平均 get=0 ms、convert=12.118 ms、lock=87.931 ms。以上均值来自整数毫秒和一位小数日志，不能当作独立高精度测量。FPS 表示提交新图像给 LVGL 的次数。
- 整段监测出现 **1 次 EV-EOF-OVF**，位于独立采集阶段首个进度报告之前；无 EV-VSYNC-OVF、FB-SIZE、Microphone DMA gap 或 panic。不能仅凭这一轮把溢出归因于 TLS，也不能保证长期运行无错误。
- 用户确认画面正常，无横条或明显卡顿；退出相机后唤醒和对话正常。

结论：本轮把供帧速度从此前约 11 fps 提高到约 16.5 fps，输出分辨率和视野保持原配置；显示仍在约 9.7 fps，图形锁等待成为明确的下一阶段限制。下一轮保持相同 PLL 和显示配置，仅将相机 DMA 上限改为 16 KB，比较接收错误及内存情况。

原始日志：`serial_clock30_pre2_dma8.log`；统计：`summary_clock30_pre2_dma8.json`。

## 第二轮：30/15 MHz、16 KB DMA、原单显示缓冲

仅将相机 DMA 配置上限改为 16384，实际分配为 15360 字节，半缓冲 7680 字节，每帧 EOF 分块数从 40 降为 20；驱动事件队列容量没有因此扩大。完整编译、应用分区检查及烧录哈希校验通过。

- 独立采集 501 帧，首末交付间隔 30,014 ms，日志为 **16.6 fps**，时间戳间隔 **59,766–60,306 µs**；该 30 秒采样内没有错误帧、超时或队列溢出。
- 180 秒整段监测出现 **1 次 EV-VSYNC-OVF 和 1 次 FB-SIZE**；异常帧为 145920 字节，比期望少 7680 字节，等于一个半 DMA 分块。异常位于约 118–128 秒、Wi-Fi 反复断线附近，只能认定时间相关，不能认定 Wi-Fi 为唯一原因。
- 启动后 50,700–180,304 ms 的 127 个预览窗口为 7.6–10.0 fps，窗口均值约 **9.717 fps**，平均 convert=12.654 ms、lock=87.323 ms。低速窗口包含联网异常期间。
- 用户确认画面正常；整段日志无 Microphone DMA gap 或 panic。

结论：增加 DMA 缓冲使这一轮独立采集间隔更均匀，但没有消除正常预览和网络活动期间的全部错误。不能仅依据最初 30 秒无错误就判定长期稳定。

日志：`serial_clock30_pre2_dma16.log`；统计：`summary_clock30_pre2_dma16.json`。

## 第三轮：保持采集配置，改用 20 行双显示缓冲

`main/Impl/Desk_Companion_graphics_esp32.c` 使用两个 9600 字节的内部 DMA 绘制缓冲，合计 19200 字节，比原配置增加 9600 字节。SPI 仍为 40 MHz，LVGL 和像素转换的编译优化保持不变。LVGL 9.2.2 的 `draw_buf_flush()` 支持双缓冲时先绘制下一块、再等待上一块发送完成；现有 esp_lvgl_port 2.7.2 通过 SPI 传输完成回调归还绘制缓冲。本轮未更改组件回调或托管组件源码。

- 完整编译、应用分区检查及烧录哈希校验通过。显示初始化后日志为 internal free=100487、DMA free=92699、DMA largest=31744 字节；这是启动时一次读数，不能当作 TLS/音频峰值余量。
- 独立采集 **16.5 fps**，498 帧、30,014 ms；时间戳间隔 59,834–180,139 µs，采样期间出现 1 次 VSYNC 队列溢出。
- 启动后 50,035–171,618 ms 的 119 个预览统计窗口为 **13.4–13.6 fps**，窗口均值约 **13.541 fps**；平均 get=0.076 ms、convert=15 ms、lock=55.756 ms。
- 整段 180 秒日志为 **1 次 EV-VSYNC-OVF、2 次 FB-SIZE**，无 EOF 溢出、Microphone DMA gap 或 panic。驱动丢弃了异常长度帧；这不能与诊断中“返回帧尺寸错误为 0”混为一谈。
- 用户确认画面正常，退出相机后的唤醒和对话正常。

结论：双显示缓冲把本轮新图像提交速率从约 9.7 fps 提高到约 13.5 fps，仍不等同于独立测得的 LCD 整帧刷新完成速率。短时接收错误尚未消除。当前相机驱动任务与 Wi-Fi 均在 CPU0，下一轮只将 `CONFIG_CAMERA_CORE1` 打开，测试调度位置是否改善接收稳定性。

日志：`serial_clock30_dma16_lcd_double20.log`；统计：`summary_clock30_dma16_lcd_double20.json`。

## 第四轮：相机驱动改到 CPU1

只把驱动任务从 CPU0 改到 CPU1，Wi-Fi 仍在 CPU0；PLL、16 KB 相机 DMA 和 20 行双显示缓冲保持第三轮配置。完整编译、应用分区检查和烧录哈希校验通过。

- 独立采集 **16.6 fps**，501 帧、30,014 ms；时间戳间隔 **59,901–60,153 µs**，无返回帧尺寸错误、取帧失败或时间戳异常。
- 启动后 44,465–179,533 ms 的 128 个预览窗口为 **13.9–14.3 fps**，窗口均值 **14.032 fps**；平均 get=0.086 ms、convert=18.961 ms、lock=49.734 ms。这里仍统计新图像提交给 LVGL 的次数。
- 整段 180 秒日志无 EV-EOF-OVF、EV-VSYNC-OVF、FB-SIZE、Microphone DMA gap 或 panic。启动时一次 Wi-Fi reason=203 断线发生在相机打开之前。
- 用户确认画面正常；退出后音频放到最终日常版一起复查。

结论：CPU1 在本轮有限监测中消除了此前观察到的接收错误，预览达到约 14 fps。换核有改善的证据，但它不证明长期运行或所有联网负载下都不会丢帧。

日志：`serial_clock30_dma16_double20_core1.log`；统计：`summary_clock30_dma16_double20_core1.json`。

## 日常版配置与防频闪时序

项目默认配置持久化为：RGB565 QVGA、XCLK 20 MHz、SYSCLK/PCLK 30/15 MHz、相机 DMA 上限 16384（实际 15360 字节）、三个 PSRAM 帧缓冲、内部 DMA 复制、相机驱动 CPU1、LCD SPI 40 MHz 和 20 行双显示缓冲。`CONFIG_DESK_COMPANION_CAMERA_CAPTURE_DIAGNOSTIC=n`，正常打开相机直接进入预览。

OV3660 上游防频闪步长固定为 98/82 行，PLL 调整后未自动更新。[原厂数据手册 §3.4.4](https://files.seeedstudio.com/wiki/SeeedStudio-XIAO-ESP32S3/res/OV3660_datasheet.pdf#page=54) 要求按行周期计算 50/60 Hz 的 10/8.33 ms 曝光步长。BSP 在快速档位下读回 HTS/VTS，通过公开 `sensor->set_reg()` 更新并逐项读回校验：

- `band50 = round(SYSCLK / (HTS × 100))`，`band60 = round(SYSCLK / (HTS × 120))`。
- 当前 30 MHz、HTS=2300、VTS=783 对应 **130/109 行**；寄存器为 `0x3A08–0x3A0B` 的 10 位字段。
- 单帧最大完整步数取 `floor(VTS / band)`，对应 **6/7**，写入 `0x3A0E/0x3A0D` 的 6 位字段。这是避免完整步数越过 VTS 的取整选择；手册文字使用最近整数，其示例的最大步数又使用向下取整。
- 保持上游光源频率选择、AEC/AGC、白平衡及夜间模式设置；不修改曝光上限、内部窗口和 HTS/VTS。超时重建到默认 PLL 时使用上游原有步长。

主机测试已覆盖 25/30/40 MHz 的步长与最大步数、寄存器读写失败后的反初始化/掉电，以及回退后恢复默认时钟、不再写快速档位防频闪寄存器。主机测试不验证真实灯光下的防频闪效果。

## 日常版烧录与最终复查

完整编译和分区检查通过：应用大小 `0x3F62A0`（4,154,016 字节），应用分区 `0x400000`，剩余 40,288 字节。<PORT> 的 `idf.py app-flash` 写入成功并通过 Flash 哈希校验。启动日志的 ELF SHA256 前缀 `b54e8454b` 与构建文件一致；`manifest_normal_final.json` 保存固件、源码和配置哈希，固件及 `sdkconfig.normal_final` 单独备份到本轮输出目录。

- 实机日志确认 SYSCLK/PCLK 为 30/15 MHz、HTS/VTS 为 2300/783，防频闪寄存器读回为 50 Hz 的 130 行 × 6、60 Hz 的 109 行 × 7。
- 用户两次打开相机，点击到首帧提交分别为 **918 ms、781 ms**，没有运行 32 秒诊断。
- 两次打开的短时预览共记录 18 个统计窗口。包含启动窗口时均值为 **13.644 fps**；第一轮首两窗口为 10.8/13.6 fps，随后 11 个窗口为 13.9–14.0 fps；第二轮首窗口为 11.2 fps，随后 4 个窗口为 13.9–14.1 fps。因用户较快退出，此处不是一分钟连续预览测试；此前第四轮已有 128 个预览统计窗口。
- 日常版整段 **150 秒**监测无 EOF/VSYNC 队列溢出、异常帧长度、Microphone DMA gap、panic 或 Guru Meditation。该时段包含两次短时预览和音频待机，不能称为 150 秒连续相机压力测试。监测进程结束后已释放 <PORT>。
- 用户确认画面正常、直接进入预览，退出后的唤醒和对话正常。日志记录两次相机音频交接后成功重建麦克风、扬声器和 AFE，恢复唤醒待机；用户反馈与串口资源恢复记录分别作为图像/听感和程序状态的依据。
- 日常版没有重复独立采集诊断；前述 16.6 fps 来自第四轮。日常版仅调整防频闪步长并关闭诊断，正常预览结果以最终串口日志为准。

日志：`serial_clock30_dma16_double20_core1_normal.log`；统计：`summary_clock30_dma16_double20_core1_normal.json`；构建/烧录日志：`build_clock30_dma16_double20_core1_normal.log` / `flash_clock30_dma16_double20_core1_normal.log`。本轮修改只使用 esp32-camera 和 esp_lvgl_port 的公开接口，没有修改托管组件源码。
