# 开机陀螺仪 ACK 与呼吸灯

每次开机在 I2C0 和 PCA9557 初始化成功后，独立探测 QMI8658A 地址应答；不依赖 OTA 自检是否执行，不要求联网。

| 器件 | 板级配置 |
| --- | --- |
| QMI8658A | I2C0，SDA GPIO1，SCL GPIO2，7 位地址 0x6B，100 kHz |
| WS2812B | DIN GPIO12，2 颗串联，GRB，RMT + DMA |

先初始化灯带并发送熄灯帧，再检测陀螺仪。收到 ACK 后，两颗灯同步绿色呼吸，约 2 秒一个周期，20 ms 更新一次，绿色峰值 64/255。亮度采用二次曲线，由优先级 1 的独立任务更新。周期包含任务调度和灯带刷新耗时，不是精确定时输出。

ACK 失败时不启动呼吸任务，灯保持熄灭并打印警告；灯带初始化、呼吸任务创建失败也只记录日志，继续原有启动流程。初始化或通信本身失败时，无法保证物理灯珠成功熄灭。此检测仅验证地址 ACK，不验证芯片标识、角速度数据或传感器内部自检。

成功日志包含 `QMI8658A ACK check passed` 和 `Green breathing started`；ACK 失败日志包含 `QMI8658A ACK check failed`。

实现位于 `main/Impl/Desk_Companion_qmi8658a.c`、`main/Impl/Desk_Companion_ws2812b.c`，由 `main/Desk_Companion_startup.c` 编排。灯带的亮、灭、释放接口先通知呼吸任务退出并等待确认，避免释放仍在使用的 RMT 资源。公开生命周期接口由调用方串行调用。

主机回归检查：`python tools/test_ota_boot_host.py`。覆盖正常/OTA 开机的 ACK 准入、无应答/超时、灯带或任务创建失败继续启动，以及启动失败时清理灯带；不替代实机 ACK、灯效及音视频并发验证。

2026-11-02 验证：ESP-IDF 5.5.5 完整构建通过，生成 `build/esp32_xiaozhi_ai.bin`，大小 0x40bdf0，6 MiB 应用分区剩余约 33%。`test_ota_boot_host.py` 和 `test_self_test_host.py` 均通过。尚未烧录或进行本次实机验证。
