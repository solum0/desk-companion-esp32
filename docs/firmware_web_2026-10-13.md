# 网页 OTA 固件管理

已部署到 `https://gateway.example.invalid/music-library/firmware.html`。
智控台导航新增“固件管理”；原参数字典中的“固件管理”和 `/#/ota-management`
也进入新页面。使用现有智控台管理员登录会话，普通账号和未登录请求无法读写 OTA 管理数据。

## 操作

1. 上传独立应用 `.bin`，最大 6 MiB；应用内版本、项目和芯片自动读取。
2. 选择已上传的版本，并勾选需要升级的设备。可选离线设备；不兼容或当前版本不低于目标版本的设备不可选。
3. 点击“发布升级”，确认目标版本和具体设备。上传本身只保存文件，不生成发布清单。
4. 查看发布记录及设备报告，按设备或结果筛选。页面每 15 秒刷新，显示成功、失败、自检失败和回滚原因。
5. “撤回发布”停止该记录仍有效的设备分配，不影响后来发布的新记录；不能中止已经开始的下载。

发布成功表示服务器已安排更新，只有收到设备报告才显示升级成功。设备沿用现有固件流程：
开机联网查询，后续每 6 小时查询，在空闲时升级。网页不发送强制重启或即时升级指令。
设备没有向后端上报实时下载百分比，页面明确显示“等待设备检查”，不虚构下载进度。
最近报告版本来自已有 OTA 结果及后续启动报告；页面显示这个版本，不能据此判断当前正在运行的瞬时状态。

## 后端

新增 `gateway/firmware_admin.py`：

| 接口 | 用途 |
| --- | --- |
| `GET /firmware/api/state` | 上传版本、管理账号绑定设备、最近 500 条报告和最近 200 次发布 |
| `POST /firmware/api/upload` | multipart 应用文件与备注；保存后不下发 |
| `POST /firmware/api/publish` | JSON `version`、`devices`；重新校验账号设备范围和版本 |
| `POST /firmware/api/withdraw` | JSON 发布记录 `id`；撤回仍归属该记录的分配 |

每次请求向原管理后端 `/user/info` 验证管理员会话；设备范围来自 `/agent/list`
和 `/device/bind/{agentId}`。写请求要求正确的 Origin。所有名称与备注均按文本渲染。
单文件校验包含 ESP32-S3 芯片号、应用描述符、项目名、数字三段版本、段长度、镜像校验字节、
内置 SHA-256 和 6 MiB 大小上限；这是服务端的上传完整性检查，不是固件运行验证。
镜像格式依据[乐鑫 esptool 的镜像定义](https://github.com/espressif/esptool/blob/master/esptool/bin_image.py)。
资源契约沿用当前项目的 `desk_companion_s3 / esp32s3 / assets_version=1`，不支持其他板型、
模型/表情资源文件、合并 Flash 镜像、签名填充镜像或 APK。

固件仍保存在 `/opt/xiaozhi/hybrid/releases`，同版本不同内容拒绝覆盖。
`<version>.meta.json` 保存名称和备注。`current.json` 新增 `assignments` 和 `publications`，
保留旧命令行清单格式；选择器优先读取每设备分配。发布清单采用原子替换，文件传输完成后才可发布。
`tools/publish_ota.py` 也保留网页的其他设备分配与历史，避免旧发布工具覆盖新页面数据。

现有 SQLite 凭据卷新增 `firmware_devices` 表，以此前 OTA 报告填充设备兼容性和最近报告版本。
继续读取原 `ota_results`，没有迁移原结果格式，也没有修改设备固件。
上传目录允许网关进程写入，采用目录原组的补充组和 setgid 共享目录；仍仅管理员 API 可写。
原 Java 固件表未修改。网页页面沿用现有音乐服务静态资源部署，固件 API 由边缘代理转发给网关。

## 部署与验证

网关镜像 `xiaozhi-hybrid-gateway:firmware-web-20261013`，页面服务镜像
`xiaozhi-music-library:firmware-web-20261013`。网关仍使用原有 base + monitor-timeout + ota.override
组合，音乐服务保持现有 app/static 目录挂载。部署脚本位于 `server/firmware-admin/deploy.py`。

云端备份：`<backup-dir>`。
一致性数据库备份：原凭据卷中的 `/data/credentials.firmware-web.before.sqlite3`。
恢复代码和 Compose 配置后重新创建对应两个服务并重载边缘代理即可回退；新增设备表可保留，
不要用旧数据库覆盖新收到的设备报告。

验证完成：

- 本机和无生产网络/挂载的云端容器：35 项后端检查通过，包含 10 项新增网页 API 检查。
- 浏览器隔离夹具：上传、备注、选中目标、确认发布、等待状态、历史结果筛选通过；无脚本错误。
- 线上 HTTPS：HTML、JS、CSS、入口脚本返回 200；匿名查询返回 401。
- 线上上传目录权限检查通过；兼容设备 1 台，已有报告 3 条，成功/回滚结果可供页面读取。
- 原 `current.json` 内容不变，仍是当前设备的 `1.0.6`，未创建生产网页发布记录。

按照用户要求，没有触发真实设备 OTA，没有验证设备下载、重启或自检。
本次也未使用管理员登录态在生产网页点击发布；实际发布行为仅在隔离夹具验证。
本地记录和 UI 示例位于 `output/firmware_web_2026-10-13`。
