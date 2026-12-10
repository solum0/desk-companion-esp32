# 聊天心情表情与语音修复

日期：2026-10-12。目标：ESP32-S3、<PORT>，LVGL 9.5.0。

## 已实现行为

- 安装并固定 `78/xiaozhi-fonts` 2.0.0，使用组件的 21 种 128 像素彩色 Noto Emoji。
- 首次语音资源、网络及音频通道都就绪后，自动显示全屏待机表情。
- 聆听显示 `confident`；后端返回本轮识别文字后进入 `THINKING` 并显示 `thinking`；说话时显示后端 `llm.emotion` 指定的心情。页面下方分别标注 Ready、Listening、Thinking、Speaking。
- 表情页和原主界面共用同一个 LVGL display，不改变显示旋转或触摸坐标配置，继承当前横屏方向。
- 表情显示期间，触摸屏幕任意位置立即恢复原主界面。该轮后续心情、语音阶段及网络重连不重新弹出；下一次有效语音唤醒重新启用全屏表情。
- 相机、远程监控、提醒响铃及配网页面优先显示。表情页只在主界面或自身为活动屏幕时进入，不抢夺其他独立页面。

## 资源与职责

`tools/prepare_expression_assets.py` 将组件 PNG 等比例居中放入 128×128 透明画布，转换为小端 RGB565A8，生成 `build/expression_assets.bin` 和带源图片哈希的 JSON 清单。构建需要 `tools/requirements-expression.txt` 中的 Pillow 12.2.0，已安装到当前 ESP-IDF Python 环境。

资源包为 1,032,880 字节，放入新增的 2 MiB `expression` 数据分区，地址 `0xd17000`。原应用、NVS、OTA、模型和提醒分区的地址与大小均保持原样。正常 `idf.py flash` 会自动写入该资源包；应用升级后资源格式或内容有变化时，应同时更新资源分区。

`Impl/desk_companion_expression_assets_port_esp32.c` 封装只读 Flash 映射，向 App 提供标准类型的资源指针和长度。设备不加载 PNG 解码器，不把完整表情资源复制到 RAM，也不引用组件的完整文字字体。App 在释放控件及图像缓存后才撤销映射。

`App/desk_companion_expression_model.c` 负责心情白名单、阶段映射、触摸后等待下一次唤醒，以及资源包格式和边界校验。`App/desk_companion_expression.c` 负责私有 LVGL 页面。网络回调只在状态锁内复制心情，LVGL 控件更新由工作任务在图形锁内完成。

## 后端心情生成

原语音服务只检查 LLM 的第一个非空文本片段，未识别到 Emoji 时固定为 happy。现在使用每次模型回复独立的流式前缀缓冲，支持前导空白及分片，并覆盖 `direct_answer` 的实际回答文本。很短的回答可能全部留在五字安全缓冲区，结束刷新时也会生成心情消息。没有表情的普通回复默认 neutral，实际工具参数不用于判断心情。

增强提示词要求模型根据回复语气选择心情前缀，保留原角色配置和工具逻辑。后端仍使用 `{"type":"llm","emotion":"sad",...}` 协议下发心情；SDK hello 显式声明 `features.emoji=true`。

服务器配置文件：`/opt/xiaozhi/voice/data/emotion-policy.json`。可设置 `enabled`、`default` 和 `allowed` 心情名称；修改后重启 voice 服务生效。默认开放全部 21 种心情。设备只接受组件支持的名称，未识别的名称不会作为文件路径使用。

部署只重建 voice 服务，采用只读文件挂载，容器重建后仍保留补丁。角色、模型、音色、其他服务和数据库配置保持原样。

心情部署备份：`<backup-dir>`。

短回复边界更新备份：`<backup-dir>`。

## 无语音音频问题的修复

真实后端测试发现 Edge TTS 的默认 `speech.platform.bing.com` 合成端点返回 HTTP 403，未收到任何音频。服务器时间与微软响应时间一致；隔离测试升级到 edge-tts 7.2.8 仍返回 403，修改 User-Agent 和 ALPN 也未恢复，因此没有把这些无效试验写入生产配置。

同一服务器、同一 `zh-CN-XiaoxiaoNeural` 音色，通过 `api.msedgeservices.com/tts/cognitiveservices/websocket/v1` 和 `synthesize` 子协议成功生成音频。该接口来自 [edge-tts 上游 7.2.3 的端点定义](https://github.com/rany2/edge-tts/blob/7.2.3/src/edge_tts/constants.py)。将此适配持久部署到 `voice/tts-edge/edge.py`，TLS 证书校验、角色音色、语速、音量和音调设置继续沿用现有逻辑。

文件输出改为临时文件写入、成功后原子替换。失败或空音频会报错并清理临时文件，避免播放方读取空 MP3。生产 edge-tts 仍为原 7.2.6；未修改全局依赖或更换语音供应商。

语音修复备份：`<backup-dir>`。

## 验证

- ESP32-S3 构建和分区检查通过。应用为 4,187,312 字节（`0x3fe4b0`），4 MiB 应用分区剩余 6,992 字节。
- 表情模型及资源包测试通过：21 种组件心情、语音就绪条件、阶段映射、触摸后抑制、下一次唤醒重新显示、忙碌页面优先、错误名称和资源边界。
- 设备 FSM 测试通过：20 个可达业务/对话组合，7,040 组事件与资源检查。现有 90 轮音频控制、50 轮相机生命周期及像素测试通过。
- 后端心情 6 项测试、Edge TTS 适配器 3 项测试通过；覆盖实际消息发送、分片前缀、短回复刷新、默认/白名单、角色参数、空音频和部分文件失败清理。
- 实际适配器成功生成 16,704 字节音频。完整后端测试对庆祝和安慰语气分别生成 laughing、sad，收到 **159 和 175 包真实 Opus 音频**及对应 TTS 文本。
- 最终短回复实测返回“好”、neutral 心情和 **32 包真实 Opus 音频**，补丁更新后语音路径继续正常。
- 烧录前读取并保存板上原 4 MiB 应用和分区表。烧录仅写入 `0x8000` 分区表、`0x10000` 应用和 `0xd17000` 表情资源，三个区域哈希校验通过，没有擦除 NVS 或重写模型。
- 实机日志记录到聆听、思考、后端心情更新、播放预缓冲、TTS 播放排空和触摸返回。用户确认：声音和表情都正常，触摸可返回。

## 证据与回退

证据位于 `output/expression_2026-10-12/`：

- `build.log`、`build-final.log`、`flash.log`：构建、资源生成和烧录校验。
- `backend-deploy.log`、`tts-deploy.log`、`backend-finalize.log`、`backend-audio-final.log`、`backend-short-final.log`：后端部署及真实 LLM/TTS 测试。
- `board.log`、`board-audio-final.log`：实机触摸、表情和音频状态日志；串口监控已停止。
- `validation-manifest.json`：最终镜像、资源包和备份的大小及 SHA256。
- `firmware-expression-final.bin`、`partition-expression-final.bin`、`expression-assets-final.bin`：本次已烧录镜像、分区表与表情资源。
- `firmware-before.bin`、`partition-before.bin`：烧录前备份。

固件回退时写回原分区表与应用即可，新增资源区域可以保留。后端回退先恢复语音修复备份中的 `compose.yaml`，再恢复心情备份中的 `compose.yaml` 并重建 voice；这两个备份均保留原文件。后端部署脚本在健康或合成校验失败时会自动恢复原服务配置。
