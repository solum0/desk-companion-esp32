# OV3660 QVGA RGB565 帧率优化

本文记录早期优化及 20/10 MHz 默认配置的结论。后续已验证 30/15 MHz、16 KB 相机 DMA、CPU1 和双显示缓冲，项目默认已更新；采集约 16.6 fps、预览提交约 14 fps，见 [后续调试报告](camera_clock_tuning_2026-10-10.md)。下文保留原阶段的实测结果。

用户提供的全屏预览日志稳定在约 6.8–6.9 fps。当前工程通过传感器 PID 校验使用 OV3660；本次修改针对 ESP32-S3、ESP-IDF 5.5.5 和 esp32-camera 2.1.7。

## 开源依据与修改

[esp32-camera 2.1.7 的 OV3660 驱动](https://github.com/espressif/esp32-camera/blob/v2.1.7/sensors/ov3660.c) 在 `set_framesize()` 中为 RGB565 使用不同 PLL 档位。QVGA 的参数为 `mul=8, sys=1, root=0, pre=0, seld5=2, pclken=1, pclk=4`；小于 QVGA 的档位改为 `seld5=0, pclk=8`。按同一驱动的 `calc_sysclk()` 公式，工程的 20 MHz XCLK 对应前者 SYSCLK=20 MHz/PCLK=10 MHz，后者 SYSCLK=40 MHz/PCLK=10 MHz。

最终默认保持上游 QVGA 的 SYSCLK=20 MHz/PCLK=10 MHz。本板直接应用小于 QVGA 的 40/10 MHz 档位时实测连续取帧超时；保留原 QVGA 比例的 40/20 MHz 档位能出帧，但显示优化后的 100 秒采样中，在联网附近出现一次 `EV-EOF-OVF`，后段出现一次 `FB-SIZE`。此时平均取帧等待为 0 ms，继续提高传感器输出没有解决 LCD 瓶颈，因此不把这个档位作为默认。

保留可选试验配置 `menuconfig → Desk Companion Startup → OV3660 faster RGB565 preview clock`，默认关闭。开启后使用 `mul=8, sys=1, root=0, pre=0, seld5=0, pclken=1, pclk=4`，对应 SYSCLK=40 MHz/PCLK=20 MHz，通过公开的 `sensor->set_pll()` 应用，保持 QVGA 输出和既有视野。PLL 调用失败时反初始化并掉电，由既有重试流程恢复；快速时钟取帧超时则自动重建驱动及传感器，当前预览退回默认 20/10 MHz。关闭预览后清除回退状态，下次打开或 Retry 再尝试配置的档位。该配置增加 DMA 压力，不承诺无丢帧或内部时钟加倍时显示帧率也加倍。

[乐鑫摄像头方案说明](https://docs.espressif.com/projects/esp-techpedia/zh_CN/latest/esp-friends/solution-introduction/camera/dvp-mipi-csi-camera-solution.html) 的性能附录指出，帧率受格式、分辨率、XCLK、空闲间隔和帧缓冲影响，驱动默认参数仍有优化空间。工程原有两个帧缓冲改为三个，给转换持有帧、队列待取帧和正在采集帧留出空间。新增帧占 153,600 字节 PSRAM；禁用 PSRAM 直写 DMA 时，各帧继续共用内部 DMA 缓冲。`CAMERA_GRAB_LATEST` 在三帧配置下有两个队列槽，不能据此声称每次取到的都是传感器最近一帧。

App 的中央 180×240 裁剪按 4:3 放大到 240×320。原来逐像素计算源位置，现改为每三个源像素产生四个目标像素；每四个目标行中有一个重复行，直接复制已转换的上一行。字节序、全部采样位置、画面比例和方向保持一致；使用字节访问，不要求输入或输出缓冲对齐。

保留内部 DMA 复制路径及 8 KB DMA 配置，因为此前直写 PSRAM 路径已有横条反馈。未增加 LVGL 内部 DMA 缓冲，也未关闭自动曝光、增益和白平衡。

## 显示侧瓶颈与优化

实机新日志在原 20 MHz LCD SPI 和 `-Og` 编译配置下，约为 6.6–6.7 fps，平均 `get=0 ms`、`convert=11–12 ms`、`lock=134–137 ms`。采集已能及时提供帧，显示刷新持锁成为主要限制。此记录见 `output/camera_fps_fast20_2026-10-10.log`，覆盖约 100 秒预览；它只证明这一轮提交速率及等待分布，未在采样开始前记录到的初始化过程不能据此推断。

参考 [乐鑫 ESP-BOX ST7789 BSP 的 40 MHz SPI 配置](https://github.com/espressif/esp-bsp/blob/master/bsp/esp-box/include/bsp/esp-box.h)，将本板 LCD SPI 从 20 MHz 提高到 40 MHz。保留 20 行、9,600 字节单 DMA 显示缓冲，避免挤占音频及 TLS 内部内存。用户已在 40 MHz 显示配置下确认画面正常。

依照 [ESP-IDF 5.5.5 构建系统的组件/单文件编译选项接口](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32s3/api-guides/build-system.html#controlling-component-compilation)，在项目根 CMake 为 LVGL 目标追加 `-O2`，在 main CMake 为相机像素转换源文件追加 `-O2`。其余代码继续使用工程的调试优化配置；修改保存在项目内，无需改动托管组件。构建的 `compile_commands.json` 已确认这两个目标的优化参数为 `-Og -O2`，最后的 `-O2` 生效。

40 MHz LCD SPI 与局部 `-O2` 版本启用试验相机时钟时，100 秒实机日志中的稳定提交速率约 9.3–9.5 fps；平均转换 12–13 ms、图形锁等待 90–93 ms。源图像处理时间没有明显改善，主要改善来自显示侧。日志为 `output/camera_fps_display_final_2026-10-10.log`。

最终固件关闭试验相机时钟，日志确认 SYSCLK=20 MHz/PCLK=10 MHz、LCD SPI=40 MHz、三个 PSRAM 帧缓冲和 7,680 字节内部 DMA 缓冲。100 秒监测中，取启动后 35–100 秒的 61 个统计窗口，提交速率为 9.9–10.0 fps，窗口算术均值 9.984 fps。各窗口的平均取帧等待为 0–7 ms（多数为 0）、转换 11–13 ms、图形锁等待 79–86 ms；窗口均值分别约为 0.115、12.0、84.918 ms。这些数值来自日志的整数毫秒及一位小数 FPS，不代表更高精度的独立测量。相比用户提供的 6.8–6.9 fps，提升约 45%；这是分轮实机观察，未单独测量 SPI 和编译优化各自的贡献。

启动与联网期间速率出现过 7.3/8.8 fps，随后恢复。100 秒采样出现一次 `EV-VSYNC-OVF`，下一秒取帧等待增加后自动恢复；没有 `FB-SIZE`、`EV-EOF-OVF` 或取帧超时。日志为 `output/camera_fps_stable_final_2026-10-10.log`。有限时间采样不代表长时间运行绝无漏帧。

## 独立采集补充验证

后续两轮“预热 2 秒、跳过转换和显示、连续采集约 30 秒”的实测得到 11.1 fps 和 10.8 fps；寄存器读回确认 DVP 输出 320×240，硬件 binning 与缩放均已启用。内部 HTS=2300、VTS=783，与 SYSCLK=20 MHz 下估算的 90.045 ms 帧周期吻合，指向内部帧时序对连续供帧的限制。第二轮覆盖联网握手，出现一次 VSYNC 队列溢出及较长帧间隔；两轮均无异常尺寸/长度或取帧失败。

所以 `get=0 ms` 仅证明预览取帧时队列已有数据，不能据此推断传感器可输出 30 fps。当前显示约 10 fps，而默认时序的独立采集约 11 fps；仅优化显示的余量约为 10–12%。更高帧率需要同时调整传感器时序与显示链路。详细方法、读回值和限制见 [独立采集诊断](camera_capture_diagnostic_2026-10-10.md)。诊断模式默认关闭。

## 耗时日志与实机判断

预览日志新增成功提交帧的平均耗时：

```text
Preview 320x240 -> 240x320 (center crop): ... fps; avg get=... ms convert=... ms lock=... ms
```

- `get`：阻塞取帧时间。持续较高时，优先检查传感器、曝光、漏帧和 DMA 错误。
- `convert`：后台裁剪缩放及归还驱动帧的时间。
- `lock`：转换后取得 LVGL 锁的等待时间，包括等待 LVGL 刷新和其它图形操作。

FPS 仍表示成功提交给 LVGL 的新帧数，不统计 LCD 实际刷新完成次数。这三个平均值只覆盖成功提交的帧；失败或退出时丢弃的帧不计入平均值。

实测应在相同光照、场景和联网状态下，打开预览等待曝光稳定，再记录至少 30 秒。核对颜色、方向、横条、`FB-SIZE`/`EV-EOF-OVF` 等错误，反复退出预览确认音频恢复。若 `lock` 成为主要耗时，再评估 LCD SPI 速度和刷新缓冲；不要仅凭提交 FPS 判断屏幕实际刷新率。

## 验证状态

- 主机逐像素校验、RGB 色条、缓冲边界、异常输入以及 50 轮相机生命周期回归通过。
- 60 轮音频控制回归通过，覆盖停止确认、关闭相机后恢复、离线与重连、停止超时及快速切换。
- 新增 BSP 主机测试检查快速/默认配置、取帧超时重建与回退、重建/PLL 失败清理、幂等归还以及关闭后重新打开，均通过；不模拟真实采集时序。
- 最终默认时钟版本已执行 `idf.py reconfigure build`，完整编译通过并烧录到 <PORT>，全部 Flash 区域哈希校验通过。
- 实机确认默认相机时钟及 40 MHz LCD 配置，稳定预览约 9.9–10.0 fps；用户已确认显示优化版本画面正常。
- 音频恢复的主机回归通过；本轮退出预览后实际语音体验仍待用户反馈。

```powershell
$env:IDF_TOOLS_PATH = '<local-idf-path>'
$env:IDF_PATH = '<local-idf-path>'
. <local-idf-path>
idf.py reconfigure build
python tools/test_camera_preview_host.py --cc C:/msys64/ucrt64/bin/gcc.exe
python tools/test_audio_control_host.py --cc C:/msys64/ucrt64/bin/gcc.exe
python tools/test_camera_bsp_host.py
```
