# LVGL 9.5.0 升级记录

日期：2026-10-12。

## 升级范围

- `main/idf_component.yml` 将 LVGL 从 9.2.2 固定升级为 9.5.0。
- 由 ESP-IDF 组件管理器更新 `dependencies.lock` 中的版本、组件哈希和清单哈希，其他组件版本不变。
- 使用本机已有的 ESP-IDF 5.5.5；`esp_lvgl_port` 保持 2.7.2，其版本约束为 `>=8,<10`。
- 本次未添加 `78/xiaozhi-fonts`，未添加聊天心情表情，也未执行烧录。

## 兼容性处理

LVGL 9.5.0 的 `lvgl.h` 不再包含图像缓存接口声明。相机预览仍需要在更新和释放图像源时调用 `lv_image_cache_drop()`，因此显式包含 `src/misc/cache/instance/lv_image_cache.h`。现有相机主机测试的头文件桩也按这一边界调整，缓存调用的图形锁检查保持有效。

初次完成代码编译后，固件为 `0x40d820` 字节，超过 4 MB 应用分区 `0xd820` 字节。为保持现有分区布局和 LVGL 的 `-O2` 编译优化，在 `sdkconfig.defaults` 及当前 `sdkconfig` 中关闭未使用的以下软件渲染像素格式：

- `LV_DRAW_SW_SUPPORT_RGB565_SWAPPED`
- `LV_DRAW_SW_SUPPORT_ARGB8888_PREMULTIPLIED`
- `LV_DRAW_SW_SUPPORT_L8`
- `LV_DRAW_SW_SUPPORT_AL88`

保留 RGB565、RGB565A8、RGB888、XRGB8888、ARGB8888、A8 和 I1。屏幕及相机预览使用 RGB565，提醒文字使用 A8 遮罩，配网二维码使用 I1。后续若新增以上已关闭格式的图像资源，应重新评估格式配置与应用分区容量。

中断后继续验证时，工作区另有显示内存配置更新：LVGL 内存池已为 32 KB、显示绘制缓冲为 32 行。本次保留这些更新，最终构建以当前工作区配置为准。

## 验证结果

- `idf.py reconfigure` 确认 LVGL 9.5.0；ESP-IDF 5.5.5 和显示端口 2.7.2 满足依赖约束。
- 当前工作区 `idf.py build` 成功，应用和 Bootloader 分区大小检查通过。
- 当前固件为 4,183,296 字节，4 MB 应用分区剩余 11,008 字节（10.75 KiB）。
- `tools/test_reminder_font_host.py` 通过：21,296 个字形的 A1 到 A8 展开、行跨度、边界和无效输入检查。该测试使用实际字体回调及模拟的 LVGL 类型，不等同于实机文字渲染验证。
- `tools/test_camera_preview_host.py` 通过：完整帧像素转换、颜色和字节序、边界检查，以及 50 次预览生命周期测试，覆盖音频停止确认、双缓冲切换、重试、关闭和资源回收。
- 未执行本次升级固件的上板烧录；真实 LCD、触摸、相机帧率及语音并发下的显示表现仍需实机验证。

最终构建日志：`output/lvgl_9_5_build_final_2026-10-12.log`。
