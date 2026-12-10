# 语音提醒 MCP 兼容修复

## 实机复现

内存修复后的双通道连接、语音识别与 TTS 已正常，但两次识别
“30 秒后提醒我喝水”后，设备在 `tools/call` 返回 `ESP_ERR_INVALID_STATE`，
云端随后提示网络问题；第三次调用返回 `Missing argument: alarm`。
这些调用没有创建提醒，不能把模型的口头承诺作为已保存证据。

通过用户提供的 SSH 连接读取后端 `device_mcp/mcp_client.py` 与
`mcp_handler.py`，确认初始化固定 ID 1、工具列表固定 ID 2，
工具调用却从 ID 1 开始；当前 SDK 会话重复 ID 检查因此拒绝前两次调用。
SDK 2.0.1 将 schema 中所有属性都视为必填，虽然工具列表声明了默认值，
省略 `alarm/time/repeat/id/weekdays` 等可选参数仍会失败。

## 改动边界

- 项目内小智同步适配层解析有效请求，为 SDK 分配内部唯一字符串 ID，
  同步响应恢复后端原始数字或字符串 ID。协议错误响应也发送并释放缓冲。
  沿用当前同步模型，不扩展异步 MCP tasks 或取消；SDK 鉴权和重复 ID 检查保留。
- 本地固定版本 `components/espressif__mcp-c-sdk` 修复参数解析：缺省使用
  schema 默认值；必填项、显式 null、错误类型、非整数、越界值继续拒绝。
  默认值临时 JSON 在正常和失败路径释放；没有 arguments 时也执行 schema 校验。
- `main/idf_component.yml` 绑定 SDK 2.0.1 本地 override，下载目录不作为补丁位置。
- 响铃结束日志记录触摸停止、延后、唤醒与超时原因，以及保存成功，方便实机核对。

## 验证

`python tools/test_mcp_compat_host.py --cc C:/msys64/ucrt64/bin/gcc.exe` 通过。
此测试从实际源码提取参数解析及同步适配函数，以真实 cJSON 编译，
模拟 SDK/网络边界；覆盖缺省布尔/字符串/整数、必填项、类型/范围、
初始化与工具调用复用 ID、数字/字符串 ID 恢复、错误响应发送与释放。
完整集成以本机 ESP-IDF 构建和串口实机测试为准。

MCP 修复版本的 ESP-IDF 5.5.5 / ESP32-S3 应用构建与分区检查通过：应用 4040160 字节，
4 MiB 分区剩余 0x25a20。SHA256 为
`8b408dd052a1e2edf80c3a41d04e7f5d7447c98611c0cde9fbc5868cd49a437a`。
<PORT> 写入 0x10000 应用区并完成 esptool 哈希校验。

编译日志为 `build/mcp_fix_build_resume_2026-10-09.log`，烧录日志为
`build/mcp_fix_flash_2026-10-09.log`，实机日志为
`build/mcp_fixed_voice_2026-10-09.log`。启动已确认初始化 ID 转为
`xiaozhi-0`、工具列表转为 `xiaozhi-1`，后端收到正常响应。

后续普通源码修改保留 Ninja 增量缓存，使用 `ninja -C build -j 4 app`。
修改构建配置时先运行 `idf.py reconfigure`；只有 sdkconfig、工具链等
会影响大量编译单元的配置变化才应预期大范围编译。此次移走日志缓存
导致一次全量构建；默认并行造成 Windows 资源不足后，保留已完成输出、
改为 4 路并行应用构建完成。当前无源码修改时的 dry-run 仅剩分区检查。

实机工具调用 ID 1 转为 `xiaozhi-2`，省略所有可选参数的
`{"text":"喝水啦，别忘了补水哦","delay_seconds":30}` 调用成功；
设备在 46960 ms 接收设置、77284 ms 报告提醒 1 到期，云端收到结果并回复“搞定”。
到期页面渲染另触发字体回调崩溃，不能把该轮声明为完整通过；
后续字体修复与闭环验证见 [字体修复](reminder_font_fix_2026-10-09.md)。
