# 提醒资源

`reminder_ring.pcm` 来自用户指定的 `esp32s3_doorbell_own/main/output.pcm`，原格式为 16 kHz、signed 16 bit little endian、双声道。先取左右声道整数平均，再按 3:2 线性插值为 24 kHz 单声道；源文件不修改。时长 0.64 秒，固件每 1.5 秒播放一次，最多持续 60 秒。转换哈希见 `reminder_ring.json`。

`reminder_cjk.bin` 是 GNU Unifont 17.0.04 的原字形子集：U+3000–303F、U+4E00–9FFF、U+FF00–FFEF，按码点顺序，每字形 16×16、1 bit、32 字节，ASCII 回退到 LVGL 默认字体。包括基本中日韩统一汉字；扩展汉字、emoji 不在此字库内。

字形使用 SIL Open Font License 1.1，授权原文见 `UNIFONT-LICENSE.txt`。GNU Unifont 由 Roman Czyborra 创建，Paul Hardy 等维护，中文字体包含 Qianqian Fang 的 Wen Quan Yi 字形；完整贡献者说明保留在 `UNIFONT-AUTHORS.txt`。此字形子集不使用原字体的保留名称作为产品字体名称。

上游来源：

- https://ftp.gnu.org/gnu/unifont/unifont-17.0.04/unifont_all-17.0.04.hex.gz
- https://ftp.gnu.org/gnu/unifont/unifont-17.0.04/unifont-17.0.04.tar.gz

复现转换：`python tools/prepare_reminder_assets.py --ring <原PCM文件> --font-source <上游hex.gz文件>`。此脚本不自动下载。
