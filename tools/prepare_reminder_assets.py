"""准备固件铃声及中文字库；铃声源文件保持不变。

python tools/prepare_reminder_assets.py --ring D:/.../output.pcm
python tools/prepare_reminder_assets.py --font-source path/to/unifont_all-17.0.04.hex.gz
"""
import argparse
import gzip
import hashlib
import json
from pathlib import Path
import struct

ROOT = Path(__file__).resolve().parents[1]
ASSETS = ROOT / "main/assets"
RANGES = [(0x3000, 0x303F), (0x4E00, 0x9FFF), (0xFF00, 0xFFEF)]

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--ring", type=Path)
    parser.add_argument("--font-source", type=Path)
    args = parser.parse_args()
    ASSETS.mkdir(exist_ok=True)
    if args.ring:
        raw = args.ring.read_bytes()
        if not raw or len(raw) % 4:
            raise ValueError("16 kHz s16le stereo source must contain complete frames")
        # 使用整数向零截断，避免浮点及左右声道求和溢出。
        mono = [int((left + right) / 2) for left, right in struct.iter_unpack("<hh", raw)]
        # 播放链路为 24 kHz；按 3:2 线性插值，保留原铃声的 0.64 秒时长。
        resampled = []
        for index in range(len(mono) * 3 // 2):
            source, fraction = divmod(index * 2, 3)
            following = mono[min(source + 1, len(mono) - 1)]
            weighted = (3 - fraction) * mono[source] + fraction * following
            resampled.append(weighted // 3 if weighted >= 0 else -((-weighted) // 3))
        output = struct.pack(f"<{len(resampled)}h", *resampled)
        (ASSETS / "reminder_ring.pcm").write_bytes(output)
        metadata = dict(source_sha256=hashlib.sha256(raw).hexdigest(),
                        output_sha256=hashlib.sha256(output).hexdigest(),
                        source_format="s16le stereo 16000 Hz", output_format="s16le mono 24000 Hz",
                        samples=len(resampled), seconds=len(resampled) / 24000)
        (ASSETS / "reminder_ring.json").write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")
        print(metadata)
    if args.font_source:
        glyphs = {}
        with gzip.open(args.font_source, "rt", encoding="ascii") as source:
            for line in source:
                code, bitmap = line.strip().split(":")
                glyphs[int(code, 16)] = bytes.fromhex(bitmap)
        output = bytearray()
        for first, last in RANGES:
            for code in range(first, last + 1):
                bitmap = glyphs[code]
                if len(bitmap) == 16:
                    bitmap = b"".join(bytes([row, 0]) for row in bitmap)
                if len(bitmap) != 32:
                    raise ValueError(f"U+{code:04X}: expected 16x16 glyph")
                output.extend(bitmap)
        (ASSETS / "reminder_cjk.bin").write_bytes(output)
        print(f"CJK bytes={len(output)}, sha256={hashlib.sha256(output).hexdigest()}")

if __name__ == "__main__":
    main()
