# 项目内 MCP SDK

来源为 Espressif `mcp-c-sdk` 2.0.1；提交信息及 Apache-2.0 许可保留在
`idf_component.yml`、`license.txt`。仅复制运行时源码、头文件及构建配置，
主组件通过 `override_path` 使用本目录，避免修改受依赖管理器维护的下载目录。

`src/esp_mcp_engine.c` 的工具参数解析修复：省略带默认值的可选参数时，
从 schema 构造参数值；缺少必填参数、显式 null、错误类型、非整数和越界整数
继续返回错误。默认值对象在所有退出路径释放。

小智服务器请求 ID 复用兼容由 `esp_xiaozhi` 同步传输适配层负责，
此 SDK 保留原有会话重复 ID 检查与鉴权。
