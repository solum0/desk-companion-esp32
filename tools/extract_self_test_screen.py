"""还原设备实际 LCD 提交缓冲的诊断截图，检查传输完整性并导出 PNG。"""
import argparse
from pathlib import Path
import re
import struct
from PIL import Image


def extract(log: Path, output: Path, kind=None):
    width = height = 0
    data = bytearray()
    written = 0
    completed = False
    for line in log.read_text(encoding="utf-8", errors="replace").splitlines():
        begin = re.fullmatch(r"(?:SELF_TEST|OTA)_SCREEN_BEGIN (\d+) (\d+) ([A-Z_]+)", line)
        if begin:
            if kind is not None and begin[3] != kind:
                width = height = written = 0
                data = bytearray()
                continue
            width, height = map(int, begin.groups()[:2])
            data = bytearray(width * height * 2)
            written = 0
        chunk = re.fullmatch(r"(?:SELF_TEST|OTA)_SCREEN_DATA (\d+) ([0-9a-f]+)", line)
        if chunk and data:
            offset = int(chunk[1])
            payload = bytes.fromhex(chunk[2])
            assert offset == written and offset + len(payload) <= len(data), "截图分块缺失或越界"
            data[offset:offset + len(payload)] = payload
            written += len(payload)
        if line in ("SELF_TEST_SCREEN_END", "OTA_SCREEN_END") and data:
            assert written == len(data) and written > 0, "截图不完整"
            completed = True
            break
    assert completed, "未找到完整截图"
    rgb = bytearray(width * height * 3)
    for index, (pixel,) in enumerate(struct.iter_unpack("<H", data)):
        red, green, blue = pixel >> 11, (pixel >> 5) & 63, pixel & 31
        rgb[index * 3:index * 3 + 3] = bytes((red * 255 // 31, green * 255 // 63, blue * 255 // 31))
    Image.frombytes("RGB", (width, height), bytes(rgb)).save(output)
    print(f"PASS screenshot: {width}x{height}, {written} bytes -> {output}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--kind")
    args = parser.parse_args()
    extract(args.log, args.output, args.kind)
