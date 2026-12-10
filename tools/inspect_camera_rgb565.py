"""用标准库把 JTAG 导出的 RGB565 帧转为 PNG，检查字节序和颜色。"""
import argparse
from pathlib import Path
import struct
import zlib


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("--width", type=int, default=320)
    parser.add_argument("--height", type=int, default=240)
    parser.add_argument("--endian", choices=["big", "little"], default="big")
    parser.add_argument("--bgr", action="store_true")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    raw = args.input.read_bytes()
    if len(raw) != args.width * args.height * 2:
        parser.error("帧大小与分辨率不匹配")
    rows = bytearray()
    chroma = 0
    colored = 0
    for y in range(args.height):
        rows.append(0)
        for x in range(args.width):
            offset = (y * args.width + x) * 2
            value = int.from_bytes(raw[offset:offset + 2], args.endian)
            r = ((value >> 11) & 31) * 255 // 31
            g = ((value >> 5) & 63) * 255 // 63
            b = (value & 31) * 255 // 31
            if args.bgr:
                r, b = b, r
            delta = max(r, g, b) - min(r, g, b)
            chroma += delta
            colored += delta > 32
            rows.extend((r, g, b))
    header = struct.pack(">IIBBBBB", args.width, args.height, 8, 2, 0, 0, 0)
    args.output.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
                            chunk(b"IDAT", zlib.compress(bytes(rows))) + chunk(b"IEND", b""))
    pixels = args.width * args.height
    print(f"{args.output}: chroma mean={chroma / pixels:.1f}, colored pixels={100 * colored / pixels:.1f}%")


if __name__ == "__main__":
    main()
