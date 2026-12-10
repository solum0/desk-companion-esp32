# 项目内 I2C 总线管理器

保留当前已验证的 i2cdev 2.1.2 源码、MIT 许可和 CMake 适配，
通过 `override_path` 使用此副本。原工作区的 `CMakeLists.txt`
与组件仓库校验值不同，纳入源码以免重新下载依赖后丢失已有适配。

迁移仅由项目配置选择 `i2cdev.c` 新主机驱动；未修改组件的通信实现。
上游版本和来源提交保留在 `idf_component.yml`。
