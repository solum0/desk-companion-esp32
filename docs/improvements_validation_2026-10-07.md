# 2026-10-07 可选改进与上板验证

设备：<PORT>，ESP32-S3，16 MB Flash / 8 MB PSRAM；工具链 ESP-IDF v5.5.5。
普通完整烧录保留 NVS 中的 Wi-Fi 凭据与设备 UUID，没有执行擦除 Flash。

## 修改

- 项目内小智 0.1.2 副本显式设置 WebSocket `network_timeout_ms=10000`，重连间隔保持 5000 ms。
- i2cdev 2.1.2、CST816D 的 LCD I2C IO 与摄像头 SCCB 同时选择新主机驱动。
- 触摸复用 PCA9557 首次访问建立的 I2C0，器件速率为 100 kHz。
- Core I2C 使用持久描述符缓存，并串行化缓存访问与裸读写；不再丢弃新驱动写入的设备句柄。
- 板级编译检查阻止重新启用 i2cdev 或摄像头旧驱动。
- 已有未提交的固件和依赖升级先保存为基线提交；发布源码提交后重新配置、构建，以 Git 提交生成真实版本号。

本地组件通过 `override_path` 声明，修改不依赖临时编辑 `managed_components`。
I2C 句柄共享依据 [ESP-IDF 新驱动接口](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/api-reference/peripherals/i2c.html)，
描述符生命周期依据 [i2cdev 2.1.2 接口](https://esp-idf-lib.github.io/i2cdev/)。

## 调试固件实测

临时在 PCA9557 初始化后加入诊断代码，选择方向寄存器 3 后读取，
不写输出或方向值；正式源码已移除诊断代码。实际日志：

```text
I2C smoke PASS: 32 probe/write/read cycles, config=0xd1, internal=128239 -> 128239
U19 PCA9557 ready at 0x19
ST7789P3 ready: 240x320
CST816D ready on FPC2, IRQ GPIO48 level=1 (pull-up)
Xiaozhi connected to server
Audio channel ready; say 你好小智 to start conversation
```

32 次探测、32 次裸写和 32 次裸读通过；首次读写后的内部空闲内存与
最后一次读写后相同，未观察到逐次创建句柄造成的内存下降。
`network_timeout_ms` 回退告警与旧 I2C 驱动告警均未出现。

新 I2C 驱动在内部上拉关闭时输出一次外部上拉提示；保持原板级电气配置。
该提示来自驱动配置分支，以上读写测试已通过。服务端仍可能提示
`No mqtt section found`，当前连接使用 WebSocket。

电脑中文合成语音播放“你好小智”和测试问题后，观察期内未收到唤醒事件，
因此不能据此宣称真人唤醒、ASR 或扬声器实际出声已验证。
本次验证覆盖 I2C、显示/触摸初始化、联网、WakeNet/音频初始化及云端音频握手；
摄像头 SCCB 已编译为新驱动，但当前启动流程不启动摄像头，未实测图像采集。

## 产物与发布验证

调试阶段串口日志（已去除完整 token）在
`build/optional_improvements_smoke_serial.log`，烧录日志在
`build/optional_improvements_smoke_flash.log`。

最终固件在提交后执行 `idf.py reconfigure build` 再完整烧录，
验证日志使用 `build/optional_improvements_release_serial.log` 与
`build/optional_improvements_release_flash.log`。核对串口 `App version`
与 `git describe --always --dirty`，且没有 `-dirty`。
临时诊断代码备份只保留于忽略的 `build/`，不进入发布源码。
