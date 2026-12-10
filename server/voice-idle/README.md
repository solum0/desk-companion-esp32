# 已绑定设备的空闲长连接

保留 MQTT 控制、WSS 音频/视频与现有传输心跳。指定设备完成认证、绑定检查和组件初始化后，
不再因 120 秒静音或 180 秒无业务活动断开连接。未启用的设备继续使用原有策略。

`XIAOZHI_PERSISTENT_DEVICE_IDS` 是 voice 服务的逗号分隔设备名单；未设置时默认关闭。
示例设备为 `02:00:00:00:00:01`，部署时填写自己的设备 MAC。此名单不绕过 WebSocket 认证或后台绑定检查。
网络异常、心跳失败、凭据到期、用户主动结束和连接最终释放仍使用原路径。

空闲时每 10 秒检查一次，沿用 `close_connection_no_voice_time`（当前 120 秒）作为资源回收阈值：

- 等待 ASR、LLM/工具调用、TTS、通话和上报队列结束，再清理临时音频与 AEC 缓存。
- 在工作线程保存记忆，不阻塞事件循环及心跳；与连接关闭时的保存操作共用锁。
- 确认新记忆摘要保存且期间没有新活动后，最多保留最近 8 个用户轮次，以及系统提示和工具示例。
  从用户轮次边界裁剪，保留轮内完整的工具调用和结果。保存失败或提供者返回旧摘要时保留历史。
- 同一空闲活动点只回收一次；收到新消息后可在下一次空闲时再次维护。

## 源码准备与验证

完整上游源码不复制进仓库。先从运行容器取得 `core/connection.py` 和
`core/handle/receiveAudioHandle.py`，分别保存为原始目录内的 `connection.py` 和
`voice-idle-receiveAudioHandle.py`。补丁脚本逐项校验源码锚点并生成 SHA-256 清单，拒绝盲目覆盖已变化的源码。

```powershell
python server/voice-idle/prepare_patch.py build/voice_idle_original build/voice_idle_patch
python server/voice-idle/test_persistent_connection.py -v
```

测试直接提取生成源码中的 120 秒和 180 秒路径运行，同时覆盖认证/初始化失败、忙碌保护、
历史裁剪、保存失败和保存期间的新活动。服务器可用 `VOICE_IDLE_PATCH` 指定补丁目录执行同一组测试。

## 部署与回退

上传 `patch/`、`deploy.py` 到独立 staging 目录，在服务器执行：

```sh
XIAOZHI_DEPLOY_ROOT=/opt/xiaozhi python3 STAGE/deploy.py STAGE 02:00:00:00:00:01
```

部署校验运行源码和补丁清单，备份 Compose 与已有挂载文件，然后只重建 `voice` 服务。
继续沿用已有的 `voice/emotions/connection.py` 挂载，新增两个只读模块挂载至 `voice/persistent/`。
健康检查或导入失败自动恢复备份。其他服务和设备固件无需更新。

备份位置记录在服务器 `voice/persistent/last-backup.txt`。手动回退应恢复备份的 `compose.yaml`
和 `destinations.json` 中原本存在的挂载文件，再执行 `docker compose up -d --no-deps --pull never --force-recreate voice`。
回退后的 Compose 不再引用新增模块，可以保留新增文件用于排查。

后续生成表情功能补丁时，应以包含本次长连接逻辑的最新 `connection.py` 为基线，保留这些挂载及环境变量。
