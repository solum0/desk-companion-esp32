# 网页表情管理

入口为智控台顶部“表情管理”，或 `https://gateway.example.invalid/music-library/expressions.html`。沿用智控台登录，仅管理员可以读取和修改全局配置，影响所有角色和小智设备。

支持设备已有的 21 种 128 像素彩色 Noto Emoji 预览；设置后端聊天心情白名单、默认表情、聆听和思考表情，以及说话时跟随后端心情或固定表情。默认开启语音识别准备就绪后自动全屏显示，触摸屏幕任意位置返回 LVGL 主界面，下次语音唤醒恢复。可关闭自动显示或触摸后的唤醒恢复。屏幕方向沿用当前 LVGL display；相机、响铃、配网和 OTA 页面保持优先级。表情页与网页预览均使用白色背景，阶段文字为深色。背光由原有显示启动流程开启。

本轮管理现有资源，不提供上传新图片。预览 PNG 来自固定版本 `78/xiaozhi-fonts 2.0.0`，与设备 DXE1 资源包使用相同来源。新图片需转换资源包并更新独立 expression 分区。

## 配置与同步

- 网关管理接口：`GET /expressions/api/config`，`PUT /expressions/api/config`。管理员身份每次向原管理服务校验；写操作校验同源 Origin。保存带 revision，其他页面已保存时返回 409，防止覆盖。
- 配置保存在后端 `voice/data/expression-settings/emotion-policy.json`，目录独立挂载给网关 `/emotion-data`，不向网关开放其他语音配置。文件经 fsync 和原子替换发布。
- 语音服务每轮创建 EmotionBuffer 时读取策略，已开始的回复保持原快照；无须重启服务，不增加 LLM 请求。未允许的心情使用默认表情。
- 固件 hello 广播 `features.expression_config=1`。网关只向支持配置的设备发送 `type=expression, op=config, v=1`，复用 MQTT 统一下行序号和锁，音频继续走 WSS。旧固件显示“需要升级固件”。
- App 复制并验证表情名称，在图形锁内应用配置；主任务发送 `op=applied` 回执。网页仅收到匹配 revision 的回执才显示“已确认”；离线设备下一次 hello 补同步。固件保存当前会话内的配置，重启后从服务器恢复。
- 不向 LLM 转发配置回执；可选配置同步故障保留语音会话。全屏显示和阶段映射由纯 C 模型负责，协议组件不操作 LVGL。

## 部署及验证

服务器备份：`<backup-dir>`。网关镜像 `xiaozhi-hybrid-gateway:expressions-web-20261013` 继承实际运行镜像，保留此前 OTA 与灯光功能；更新现有 ota.override.yaml 的镜像和独立配置目录挂载。Music Library 静态服务和既有智控台导航追加入口；Nginx 转发表情 API。部署脚本包含代码漂移检查、备份、健康检查及失败恢复。

测试记录在 `output/expression_web_2026-10-13/` 与 `output/playwright/`。

- 网关 40 项隔离测试通过，覆盖原会话/音频排序、OTA、灯光和新增表情权限、同源、冲突、输入验证、离线保存、旧固件跳过、下发及回执。
- 设备纯 C 表情模型测试通过，包括关闭显示、首次唤醒显示、触摸保持主界面、阶段配置和资源边界；后端策略测试覆盖下一轮热读取和当前轮快照。
- Playwright 验证实际表情管理页及智控台导航，21 张图片无加载失败；390 px 手机视口无横向溢出；隔离夹具验证选择、保存和同步状态。
- 实际 HTTPS 管理员权限及 Origin 检查通过。网页设置默认 happy、聆听 cool、思考 confused、说话 loving 后，ESP32 对 revision 2 回执；随后恢复原设置，revision 3 再次回执。
- 固件 1.0.7 已通过设备 OTA、8 项自检及结果上报；1.0.8 将设备表情背景改为白色，并再次通过自检和配置回执。最终 1.0.9 修复 OTA 自检与表情页共享映射的生命周期：每次成功 open 引用一次，配对 close 只在最后一次使用结束时解除映射，失败的 open 不关闭其他使用者。实际映射实现的主机回归验证覆盖自检结束后页面仍可读取资源，以及错误、重复关闭和重新打开。
- 实际后端短回复返回“好”，生成 neutral 心情并返回 32 个 Opus 音频包，语音回归通过。
- 最终 1.0.9 已经在 `02:00:00:00:00:01` 完成 OTA，8 项自检通过并上报升级成功；自检后的串口出现 `Expression: phase=Ready emotion=neutral` 及 `Fullscreen expression shown: wake=0`，证明映射保留后表情页正常恢复。再次修改设置并收到 revision 4 回执，恢复用户原设置后收到 revision 5 回执。
- 音乐库原有 9 项测试在服务容器通过。隔离临时目录放在 /music/.incoming，避免容器 /tmp 的容量限制；未修改现有歌曲。
