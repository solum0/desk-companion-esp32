# OTA 下载与回滚

后续启动策略已调整为只在 OTA 首次重启、联网和语音启动后自检，并上传结果。
当前行为与新验证记录见 [OTA 后自检与结果上传](ota_wifi_voice_self_test_2026-10-13.md)。
本文保留首次下载/回滚实现和当时的实机记录。

## 使用约定

发布版本在 `config/firmware_version.h` 的 `DESK_FIRMWARE_VERSION` 宏中维护，采用数字三段版本。
提交号单独记录，不能复用同一版本替换二进制。当前板型 `desk_companion_s3`、芯片 `esp32s3`、
资源契约版本 1。应用大小上限为 6 MiB；模型和表情资源不随应用 OTA 改写。

设备每次开机先执行本地 8 项自检。普通开机自检通过后直接进入业务，不展示成功页。
OTA 新镜像通过自检后才调用有效确认；失败则记录简短原因并回滚上一有效镜像。
例如故障页显示 `Camera error`，回滚后的结果页显示 `OTA rolled back` / `Camera error`。
麦克风检查连续 PCM、丢帧和恒定采样，AFE 检查本地处理链路；无需说指定口令。
这些检查不等同于云端识别准确率测试，网络或服务暂时不可用不作为硬件故障。

只有已通过本次自检、已联网、处于语音唤醒待机 IDLE 且资源已释放的设备允许开始 OTA。
语音对话结束即符合空闲条件，没有额外空闲延时。准入与唤醒共用状态锁，
对话、相机、监控、响铃、配网状态不接受 OTA；即将到期（5 分钟内）或待处理提醒也会延后。
开始后暂停拾音和本地唤醒、释放音频及聊天连接，防止升级中重新占用硬件。
屏幕显示下载进度、百分比、校验和重启状态；下载失败后恢复正常连接及语音。

## 下载和启动状态

App 的版本/manifest 校验是独立 C 模型；平台 Impl 负责 HTTPS、SHA-256、NVS 日志和 Flash。
状态机增加 UPDATING 独占态。镜像必须来自配置的同一 HTTPS 来源，禁止跳转；
拒绝相同或更低版本、错误板型/芯片/资源契约、异常大小或 SHA-256。
下载只擦写非运行槽，完整校验镜像、项目和版本后才选择下一启动槽。
分区保持双 6 MiB，NVS、模型、提醒和表情分区地址不变。

NVS `desk_ota/state` 记录 DOWNLOADING → STAGED → PENDING → SUCCESS / ROLLED_BACK / FAILED。
下载中复位仍启动旧有效镜像；候选镜像未经确认就复位由 bootloader 自动回滚。
自检失败主动标记无效并重启，失败版本持久屏蔽，避免反复下载安装。
结果页只展示一次：OTA 成功约 5 秒，失败或回滚约 8 秒。
瞬时下载失败退避 1 分钟、5 分钟、15 分钟、1 小时；镜像错误会屏蔽版本。
启动取得连接信息时检查新版，后续默认每 6 小时只读查询，不轮换聊天凭据。
HTTP 读超时 5 秒、下载总时限默认 180 秒；停止或网络代次改变会取消下载。

## 发布

正常发布先提交完整源码、配置和锁文件，再递增版本宏并编译：

```powershell
idf.py reconfigure build
python tools/publish_ota.py build/esp32_xiaozhi_ai.bin --device 02:00:00:00:00:01 --deploy --server operator@gateway.example.invalid --release-dir /opt/xiaozhi/hybrid/releases
```

工具校验 ESP32-S3 应用描述符、版本、项目和大小，计算 SHA-256；拒绝未提交源码。
仅用于明确设备范围的开发验证可加 `--development`，清单会保留开发标记和构建提交号。
工具默认读取用户的 `.ssh/id_ed25519`，使用 IdentitiesOnly / BatchMode，上传到
`/opt/xiaozhi/hybrid/releases`。先校验镜像并安装为 `<版本>.bin`，
再原子替换 `current.json`；已存在同版本不同内容会被拒绝。
现在也可通过 [网页固件管理](firmware_web_2026-10-13.md) 上传、选择设备发布及查看结果。
停止下发请在网页撤回对应发布；新版清单的每设备 `assignments` 优先于旧的全局 `enabled`，
只改全局 `enabled=false` 不会关闭已经建立的设备分配。
不得删除正在被下载的版本，也不要通过降低版本强迫设备重装。

部署使用 `compose.yaml`、`monitor-timeout.override.yaml`、`ota.override.yaml` 三个 Compose 文件。
网关镜像 `xiaozhi-hybrid-gateway:ota-20261013`，固件目录只读挂载；原凭据卷继续使用。
Nginx 为固件路径增加代理，TLS 校验保持开启。未更改其他项目服务或数据库固件表。
服务器部署备份：`<backup-dir>`。
本地串口改写前保存了 64 KiB 启动区、旧构建及配置：`output/ota_2026-10-13`。
此前完整 Flash 备份在 `output/self_test_2026-10-13`。

## 验证记录

主机验证：实际 C 状态机 21 个可达状态、8064 次事件/资源约束检查；
版本/manifest 模型测试；音频控制 90 次生命周期检查；服务器容器内 18 项网关/固件测试通过。
实际 HTTPS 查询确认只有指定设备收到 manifest，其他设备返回 204。
实机升级、中断及回滚日志与界面截图记录在 `output/ota_2026-10-13`。
实机验证如下：

| 场景 | 结果 |
| --- | --- |
| `1.0.0` 基线 | 串口仅写 bootloader 和应用，8 项自检通过，进入语音待机 |
| 下载 `1.0.1` 到 30% 复位 | 再次启动的版本仍是 `1.0.0`，显示下载中断；自动重新下载 |
| `1.0.0` → `1.0.1` | 下载 4,217,248 字节至 `ota_1`，完整 SHA-256 校验通过，约 59 秒完成；新启动 pending=1，自检 8 项通过后 `OTA_CONFIRMED` |
| `1.0.1` → 故障演示 `1.0.2` | 下载至 `ota_0`，约 76 秒；自检摄像头失败，保存 `Camera error` 并自动回滚 |
| 回滚 `1.0.1` | 运行 `ota_1`，pending=0、journal phase=ROLLED_BACK；再次自检通过并恢复待机；服务器仍提供 `1.0.2` 时不再开始下载 |
| `1.0.1` → 正常 `1.0.3` | 下载 4,216,592 字节至 `ota_0`，约 143 秒；自检 8 项通过后确认有效，恢复语音唤醒待机；故障模拟与截图诊断关闭 |

LCD 提交缓冲区导出的实际画面：

![下载进度 50%](../output/ota_2026-10-13/ota.progress.png)
![升级成功](../output/ota_2026-10-13/ota.success.png)
![回滚并显示摄像头错误](../output/ota_2026-10-13/ota.rollback.png)

日志：`serial.upgrade.1.0.1.log`、`serial.rollback.1.0.2.log`，均在上述 output 目录。
演示镜像 `1.0.2` 必须保持故障标记，不能作为正常版本再次下发。
该演示镜像已从服务器公开下载目录移入部署备份目录，避免误取。

最终设备运行 `1.0.3`，服务器清单同为 `1.0.3`，仍只针对本次连接的设备。
镜像 SHA-256：`a951e2eaa40c4f755d42883e58d3c39f0a9d7ccc1a704c083fd2ca076b6ce587`。
最终普通自检麦克风 100 帧、无序号丢帧且 PCM 有变化，本地 AFE 通过；正常启动无自检成功页。
最终日志为 `serial.final.1.0.3.log`，已确认 `OTA_CONFIRMED version=1.0.3 self_test=PASS`、
`connecting -> idle` 和 `WakeNet enabled: result=1`。固件、bootloader、配置及 CMake 诊断开关归档于 `final/`。
正式发布拒绝未提交源码、同版本不同内容、错误芯片的检查也已用最终镜像验证。

故障验证选项 `DESK_SELF_TEST_CAMERA_FAILURE_DEMO` 仅用于模拟找不到摄像头；
`DESK_SELF_TEST_SCREEN_CAPTURE` 仅用于导出 LCD 实际提交缓冲区。正式运行均关闭。
`tools/monitor_voice_board.py --reset-on-ota-progress 30` 可在下载 30% 时复位一次，
验证下载中断；该复位测试不等同于物理断电、Flash 老化或全故障组合验证。
