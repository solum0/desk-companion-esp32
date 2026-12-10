"""将组件的彩色 PNG 打包为只读 RGB565A8 资源，不占用应用分区。"""
import argparse
import hashlib
import json
from pathlib import Path
import struct

from PIL import Image

HEADER = struct.Struct("<4sHHHHI")
ENTRY = struct.Struct("<24sII")
SIZE = 128


def build(component_dir: Path, output: Path):
    sources = sorted((component_dir / "png/noto-color-emoji_128").glob("*.png"))
    if len(sources) != 21:
        raise ValueError("Expected the 21 XiaoZhi Noto emotions")
    index = bytearray()
    pixels = bytearray()
    offset = HEADER.size + ENTRY.size * len(sources)
    manifest = []
    for source in sources:
        name = source.stem.encode("ascii")
        if len(name) >= 24:
            raise ValueError("Emotion name exceeds resource format")
        image = Image.open(source).convert("RGBA")
        if image.width > SIZE or image.height > SIZE:
            raise ValueError(f"Unexpected image dimensions: {source}")
        # 保持组件图片比例，把不同高度的 Emoji 居中放入同尺寸透明画布。
        canvas = Image.new("RGBA", (SIZE, SIZE))
        canvas.paste(image, ((SIZE - image.width) // 2, (SIZE - image.height) // 2))
        color = bytearray()
        alpha = bytearray()
        for red, green, blue, opacity in canvas.get_flattened_data():
            color += struct.pack("<H", ((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3))
            alpha.append(opacity)
        bitmap = color + alpha
        index += ENTRY.pack(name, offset + len(pixels), len(bitmap))
        pixels += bitmap
        manifest.append({"name": source.stem, "source_sha256": hashlib.sha256(source.read_bytes()).hexdigest()})
    total = offset + len(pixels)
    bundle = HEADER.pack(b"DXE1", 1, SIZE, SIZE, len(sources), total) + index + pixels
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_bytes(bundle)
    output.with_suffix(".json").write_text(json.dumps({
        "component": "78/xiaozhi-fonts", "version": "2.0.0", "format": "RGB565A8",
        "width": SIZE, "height": SIZE, "bytes": len(bundle),
        "sha256": hashlib.sha256(bundle).hexdigest(), "emotions": manifest,
    }, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"Expression assets: {len(sources)} emotions, {len(bundle)} bytes")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--component-dir", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    build(args.component_dir, args.output)
