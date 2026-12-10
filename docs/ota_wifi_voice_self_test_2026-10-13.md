# OTA 后联网、语音与自检顺序调整

本次调整替代此前“每次开机、联网前自检”的策略。普通开机不运行自检；只有 bootloader
标记为 PENDING_VERIFY 的 OTA 新镜像需要验证。顺序按产品要求为：

**连接 Wi-Fi → 启动语音 → 自检 → 确认固件 → 上传结果。**

语音启动包括聊天通道握手及本地采集、播放任务启动。App 看到语音资源就绪后，
在空闲状态原子取得 UPDATING 独占状态，短暂停止音频并释放聊天连接，执行原有 8 项
硬件/本地 AFE 检查。这样诊断不会与业务同时读写 I2S、AFE 或摄像头。
通过后确认镜像有效、上传结果、显示 OTA 结果页，再恢复语音。
自检成功仍不显示独立的自检成功页；OTA 成功页与简短英文失败提示保留。
已经进入对话的设备会先结束对话再检查，不因用户正在对话而误报语音启动超时。

普通重启复用已有效的镜像状态，直接启动联网和语音。回滚后的旧镜像也不重复自检，
联网后上传最终回滚结果并显示原失败原因。新镜像尚未验证时掉电，仍由 bootloader 回滚。
等待 Wi-Fi 默认 120 秒；首次联网后等待语音启动 120 秒。超时记录 `Wi-Fi timeout` 或
`Voice startup timeout` 并回滚，不把这些超时显示成摄像头或麦克风故障。

## 结果上传

设备通过 `POST /xiaozhi/hybrid/firmware/result` 上传，复用已持久化的设备票据，
服务端核对 Device-Id、Client-Id 与票据身份。结果包含：

- `report_id`：同一次 OTA 的稳定标识，重试不会重复插入。
- `target_version`、`previous_version`、`running_version`。
- `result`：`success`、`failed`、`self_test_failed`、`rolled_back`。
- `reason`：例如 `Camera error`。
- `board`、`chip`。

服务端在现有私有 SQLite 数据卷的 `ota_results` 表保存结果，`success` 列明确保存 1/0。
同一报告由自检失败更新为最终回滚，迟到的失败重试不能覆盖成功或回滚终态。
返回 204 表示已经落库。设备 NVS 独立 `desk_ota/report` 记录未上传结果及 ACK 状态，
兼容已有 `desk_ota/state`；上传失败不会撤销已确认有效的镜像。
设备在联网后的空闲/连接阶段每分钟重试，票据过期则等正常业务刷新票据。
未完成上一次结果上传前，暂缓下一次 OTA，避免覆盖待发送的结果。
普通重启不会制造新的成功报告，也不会重复显示已经展示过的结果。

## 构建与部署

版本宏仍在 `config/firmware_version.h`，双 6 MiB 分区、模型、提醒和表情资源地址均沿用原布局。
配置改用 `CONFIG_DESK_COMPANION_SELF_TEST_AFTER_OTA=y`，
`CONFIG_DESK_COMPANION_OTA_BOOT_WIFI_TIMEOUT_SECONDS=120`。
故障演示和屏幕截图诊断在最终正常版本关闭。

后端镜像 `xiaozhi-hybrid-gateway:ota-wifi-20261013` 复用此前 OTA 镜像的依赖，更新网关代码。
Compose 仍使用 base + monitor-timeout + ota.override 三个文件，只重新创建 gateway。
现有 Nginx firmware 路径已经代理结果接口，无需修改 TLS 服务。
部署文件备份在 `<backup-dir>`，
迁移前 SQLite 一致性备份保存在私有卷 `/data/credentials.ota-wifi-20261013.before.sqlite3`。

发布仍使用 `tools/publish_ota.py --device ... --development --deploy`，本轮只下发当前连接的设备。
记录目录为 `output/ota_wifi_2026-10-13`。固件由真实 OTA 安装，不覆盖分区或已有 NVS 数据。

## 验证

主机编译实际启动和验证函数，验证普通开机跳过、Wi-Fi/语音条件、硬件独占、
确认后上传及失败时不错误恢复业务。状态机 8064 次事件/资源检查和音频控制 90 次生命周期通过。
服务器容器内 20 项测试通过，包括报告身份鉴权、参数校验、幂等更新和回滚终态保护。

实机 `1.0.3 → 1.0.4` 已确认按以下日志顺序执行：

| 新镜像启动后的时间 | 事件 |
| --- | --- |
| 6.157 秒 | Wi-Fi 获得 IP |
| 12.137 秒 | Audio ON，语音已启动 |
| 12.138 秒 | 取得 OTA 自检独占状态 |
| 12.844 秒 | 自检开始 |
| 15.684 秒 | 8 项自检通过 |
| 15.700 秒 | OTA_CONFIRMED |
| 17.949 秒 | 结果上传成功并保存 ACK |
| 29.639 秒 | 语音恢复 |

后端实测记录为目标/运行版本 `1.0.4`、`result=success`、`success=1`。
本轮下载第一次发生 TLS 中断，设备恢复语音并在退避后成功重新下载，未错误切换启动槽。
再次普通重启 `1.0.4`，日志为 `Normal boot: OTA self-test skipped`，没有 SELF_TEST_BEGIN，
Wi-Fi 和语音正常启动。相关日志：`serial.upgrade.1.0.4.log`、`serial.normal.1.0.4.log`。

故障演示 `1.0.5` 同样先联网并启动语音，然后自检报告 `Camera error`。
先上传 `self_test_failed`，自动回滚 `1.0.4`；旧镜像不重复自检，最终报告更新为
`rolled_back`、目标 `1.0.5`、运行 `1.0.4`、`success=0`、原因 `Camera error`。
回滚后的首次上传发生连接错误，NVS 保留结果，下一次分钟重试成功；后端只保留同一报告的一条记录。
相关日志：`serial.rollback.1.0.5.log`。

最终正常版本为 `1.0.6`，真实 OTA 安装至 `ota_0`。新启动先联网和启动语音，
8 项自检通过后确认有效，上报 `target_version=running_version=1.0.6`、
`result=success`、`success=1`，随后语音恢复。故障模拟与截图诊断均关闭。
最终镜像 4,219,456 字节，SHA-256：
`ea52df876649fd78352de69714a974223b5a678d385affdf1bd7e67d7be3eeec`。
固件、bootloader、sdkconfig 与 CMake 开关归档在 `final/`，日志为 `serial.final.1.0.6.log`。
故障演示 `1.0.5` 已从公开下载目录移至服务器部署备份，发布目录只选择正常 `1.0.6`。
最终 `1.0.6` 再次普通重启也已实测：pending=0、自检次数 0、没有新增结果上传，语音正常启动。
日志 `serial.normal.1.0.6.log`，顺序断言 `verification.json`，后端去重结果快照 `server.results.final.json`。
