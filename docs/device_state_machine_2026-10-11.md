# 设备状态机

设备业务状态集中在 `main/App/desk_companion_device_state.c/.h`，由 `Desk_Companion_xiaozhi_app.c` 绑定现有事件和资源生命周期。模型使用标准 C，不依赖 ESP-IDF、FreeRTOS、LVGL 或硬件驱动。

## 状态和转换

| 状态 | 含义及主要下一步 |
|---|---|
| `STOPPED` | 服务未启动；START 后进入连接准备 |
| `CONNECTING` | 普通模式下网络、音频通道、音频资源尚未就绪，或旧媒体资源仍在退出 |
| `IDLE` | 等待语音唤醒，允许云端监控和 Wi-Fi 三连击配网 |
| `WAKING` | 唤醒已检测，待工作任务发送唤醒和 listen |
| `LISTENING` | 对话录音上传，收到有效 TTS start 后进入播放 |
| `SPEAKING` | 播放/排空 TTS；唤醒可打断播放 |
| `RESUMING` | 回答已排空，准备恢复本轮对话录音；仍属于对话忙碌 |
| `CAMERA_PREVIEW` | 本地预览；关闭且释放相机资源后恢复普通模式 |
| `MONITOR_STARTING` | 监控准入已占用，等待相机启动确认 |
| `MONITORING` | 云端相机和双向音频监控 |
| `MONITOR_STOPPING` | 已请求停止监控，等待资源真正退出；失败重试期间仍忙碌 |
| `RINGING` | 提醒响铃；检测到唤醒时先清理并确认提醒，再进入 WAKING |
| `PROVISIONING` | BLE 配网准备或配网中，阻止新的语音和相机业务 |
| `STOPPING` | 服务关闭中；所有新的业务请求被拒绝 |

普通业务模式中的对话子状态只能是 IDLE、WAKING、LISTENING、SPEAKING、RESUMING；响铃模式只保留 IDLE 或 WAKING 子状态。预览、监控、配网等模式不同时持有有效对话。模型另保存预览请求前的对话子状态，仅用于 UI 打开失败时取消请求、恢复原对话。

```mermaid
stateDiagram-v2
    [*] --> STOPPED
    STOPPED --> CONNECTING: START
    CONNECTING --> IDLE: Wi-Fi / hello / audio ready
    IDLE --> WAKING: WAKE
    WAKING --> LISTENING: LISTEN
    LISTENING --> SPEAKING: TTS_START
    SPEAKING --> RESUMING: TTS_DRAINED
    SPEAKING --> WAKING: WAKE interruption
    RESUMING --> LISTENING: LISTEN
    LISTENING --> IDLE: DIALOGUE_END
    IDLE --> MONITOR_STARTING: MONITOR_START
    MONITOR_STARTING --> MONITORING: MONITOR_READY
    MONITORING --> MONITOR_STOPPING: MONITOR_STOP
    MONITOR_STOPPING --> IDLE: MONITOR_STOPPED
    IDLE --> PROVISIONING: PROVISION_REQUEST
    PROVISIONING --> CONNECTING: PROVISION_END
    IDLE --> CAMERA_PREVIEW: PREVIEW_OPEN
    CAMERA_PREVIEW --> CONNECTING: PREVIEW_CLOSED
    IDLE --> RINGING: RING_START
    RINGING --> WAKING: WAKE then RING_END
    IDLE --> STOPPING: STOP
    STOPPING --> STOPPED: cleanup completed
```

图中展示主要路径。响铃还可抢占录音、播放、预览和监控；预览可中断普通对话。对话超时、音频错误和通道释放会通过统一事件结束对话，业务关闭可从任何运行状态发起。

## 准入与资源边界

- 云端监控仅从普通待机进入，同时要求网络、hello、语音资源及相机就绪，没有旧监控/预览资源等待退出。
- Wi-Fi 三连击配网仅从普通模式的待机子状态进入；离线但资源已空闲也允许。唤醒待机持续的 AFE 采样不算对话录音。录音、播放、恢复录音、待处理唤醒、响铃、预览和监控均拒绝配网。
- 准入先占用业务状态，再在锁外启动资源操作。触摸回调不执行 BLE 或协议清理。进入配网后仍等待音频控制任务的退出确认，确认超时不启动 BLE。
- 首次或自动 BLE 配网的二维码通知由工作任务提交配网事件；响铃结束前不抢走响铃状态。二维码已到达但工作任务尚未处理时，资源上下文也阻止新的媒体业务。
- 监控停止超时保留 MONITOR_STOPPING 和资源存活标志，工作任务继续重试。响铃抢占监控时，业务状态可以先变为 RINGING，旧监控资源仍由原工作任务负责释放。
- 预览打开失败发 PREVIEW_CANCEL 恢复原对话；正常关闭发 PREVIEW_CLOSED，等资源释放后再等待网络/音频就绪。
- 提醒领取与准入之间若收到配网或唤醒事件，归还提醒领取权，不丢弃提醒、不写 NVS；稍后重新尝试。

业务状态实例的所有读写由 `s_network_lock` 保护。TTS 锁继续串行化唤醒、播放、响铃和音频退出，媒体锁继续保护发送与 SDK 会话销毁。锁内只做模型运算、状态快照；网络请求、任务退出等待、LVGL 和日志在锁外执行。独立音频控制和响铃任务保持不变，HTTP 请求不阻塞触摸音频交接和响铃。

读取当前状态：

```c
desk_device_state_t state = desk_companion_xiaozhi_app_get_state();
const char *name = desk_device_state_name(state);
```

工作任务输出 `Device state: ... -> ... (generation=...)`。日志记录工作任务观察到的状态快照和模型代次；任务阻塞期间发生的中间状态可能合并，不作为完整事件轨迹。业务处理使用锁中的当前状态，不依赖日志或 UI 缓存。

## 验证

```powershell
python tools/test_device_state_host.py --cc C:/msys64/ucrt64/bin/gcc.exe
python tools/test_wifi_reprovision_host.py --cc C:/msys64/ucrt64/bin/gcc.exe
python tools/test_audio_control_host.py --cc C:/msys64/ucrt64/bin/gcc.exe
python tools/test_reminder_service_host.py --cc C:/msys64/ucrt64/bin/gcc.exe
python tools/test_camera_preview_host.py --cc C:/msys64/ucrt64/bin/gcc.exe
```

状态模型遍历 18 个可达内部状态组合、全部事件以及 16 种资源条件，共 6,048 组检查，验证拒绝事件不修改实例、业务互斥、响铃唤醒恢复、监控退出确认和预览失败恢复。App 函数测试验证忙碌监控回复不改变录音/播放模式、唤醒打断、监控/配网拒绝唤醒、三连击准入及资源释放顺序。音频控制测试覆盖 90 轮启停、握手门控、退出重试和启动中发生状态切换；提醒测试验证归还领取权不写 NVS。

ESP32-S3 的 ESP-IDF 构建日志与主机测试输出保存在 `output/device_state_machine_2026-10-11/`。主机测试不模拟真实 FreeRTOS 并发、传感器时序、麦克风/扬声器 DMA 或 BLE，仍需上板验证连续唤醒、播放打断、监控/响铃交接、多轮配网以及断网恢复。

本次构建应用大小 `0x3fc780`，4 MB 应用分区剩余 `0x3880`（约 14.1 KiB），仍在分区范围内；编译器提示应用分区接近满容量。尚未烧录设备。
