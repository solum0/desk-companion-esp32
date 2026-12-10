# 第三方组件与资源

- [Espressif ESP32 Camera](https://github.com/espressif/esp32-camera)、[ESP Xiaozhi](https://components.espressif.com/components/espressif/esp_xiaozhi) 和 [MCP C SDK](https://components.espressif.com/components/espressif/mcp-c-sdk) 的本地副本采用 Apache-2.0，保留各组件目录中的许可文件、版权和修改说明。
- [esp-idf-lib i2cdev](https://github.com/esp-idf-lib/i2cdev) 采用 MIT，保留其独立许可证。
- [Google Noto Emoji](https://github.com/googlefonts/noto-emoji#license) 的表情图片经 [78/noto-fonts](https://github.com/78/noto-fonts) 提供，按 [Apache-2.0](licenses/Apache-2.0.txt) 分发。`tools/prepare_expression_assets.py` 将这些资源用于固件和网页，并为网页图片合成白色背景。
- 提醒中文字库由 [GNU Unifont](https://unifoundry.com/unifont/) 生成，适用 [原组件许可及字体例外](main/assets/UNIFONT-LICENSE.txt)。
- 构建时下载的 ESP-IDF 组件和容器依赖适用各自的许可证。
