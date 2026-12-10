"""为本地 UI 夹具生成一张合法的灰度基线 JPEG，不引入第三方依赖。

仅用于 Windows 浏览器渲染验证：真实设备出图由固件与实机验证覆盖。
"""
import math
import struct

ZIGZAG = [
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
]
QUANT = [
    16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55,
    14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29, 51, 87, 80, 62,
    18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92,
    49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99,
]
BITS_DC = [0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0]
VALS_DC = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11]
BITS_AC = [0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7D]
VALS_AC = [
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
    0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0,
    0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
    0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
    0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
    0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5,
    0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2,
    0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8,
    0xF9, 0xFA,
]
COS = [[math.cos((2 * x + 1) * u * math.pi / 16) for u in range(8)] for x in range(8)]


def _codes(bits, values):
    table, code, index = {}, 0, 0
    for length in range(1, 17):
        for _ in range(bits[length - 1]):
            table[values[index]] = (code, length)
            index += 1
            code += 1
        code <<= 1
    return table


class _Writer:
    def __init__(self):
        self.data = bytearray()
        self.bits = 0
        self.count = 0

    def write(self, code, length):
        for shift in range(length - 1, -1, -1):
            self.bits = (self.bits << 1) | ((code >> shift) & 1)
            self.count += 1
            if self.count == 8:
                self.data.append(self.bits & 0xFF)
                if self.data[-1] == 0xFF:
                    self.data.append(0x00)
                self.bits = self.count = 0

    def flush(self):
        while self.count:
            self.write(1, 1)


def _magnitude(value):
    size = abs(value).bit_length()
    if value < 0:
        value += (1 << size) - 1
    return size, value


def _fdct(block):
    out = [0.0] * 64
    for v in range(8):
        for u in range(8):
            total = 0.0
            for y in range(8):
                for x in range(8):
                    total += block[y * 8 + x] * COS[x][u] * COS[y][v]
            cu = 1 / math.sqrt(2) if u == 0 else 1.0
            cv = 1 / math.sqrt(2) if v == 0 else 1.0
            out[v * 8 + u] = 0.25 * cu * cv * total
    return out


def encode_gray(width, height, pixel):
    """按 (x, y) -> 0..255 的像素函数编码为灰度基线 JPEG。"""
    dc_codes = _codes(BITS_DC, VALS_DC)
    ac_codes = _codes(BITS_AC, VALS_AC)
    out = bytearray([0xFF, 0xD8])

    # SOF0 必须包含长度和分量 ID，不能只写采样参数。
    out += bytes([0xFF, 0xC0]) + struct.pack(">HBHHBBBB", 11, 8, height, width, 1, 1, 0x11, 0)
    out += bytes([0xFF, 0xC4, 0x00, 0x1F]) + bytes([0x00] + BITS_DC + VALS_DC)
    out += bytes([0xFF, 0xC4, 0x00, 0xB5]) + bytes([0x10] + BITS_AC + VALS_AC)
    out += bytes([0xFF, 0xDB, 0x00, 0x43, 0x00]) + bytes(QUANT[i] for i in ZIGZAG)
    out += bytes([0xFF, 0xDA, 0x00, 0x08, 0x01, 0x01, 0x00, 0x00, 0x3F, 0x00])

    writer = _Writer()
    previous = 0
    for by in range(0, height, 8):
        for bx in range(0, width, 8):
            block = [pixel(min(bx + x, width - 1), min(by + y, height - 1))
                     for y in range(8) for x in range(8)]
            coeff = _fdct([value - 128 for value in block])
            quantized = [int(round(coeff[i] / QUANT[i])) for i in range(64)]
            ordered = [quantized[ZIGZAG[i]] for i in range(64)]

            diff = ordered[0] - previous
            previous = ordered[0]
            size, value = _magnitude(diff)
            code, length = dc_codes[size]
            writer.write(code, length)
            if size:
                writer.write(value, size)

            run = 0
            for index in range(1, 64):
                if ordered[index] == 0:
                    run += 1
                    continue
                while run > 15:
                    code, length = ac_codes[0xF0]
                    writer.write(code, length)
                    run -= 16
                size, value = _magnitude(ordered[index])
                code, length = ac_codes[(run << 4) | size]
                writer.write(code, length)
                writer.write(value, size)
                run = 0
            if run:
                code, length = ac_codes[0x00]
                writer.write(code, length)

    writer.flush()
    out += writer.data
    out += bytes([0xFF, 0xD9])
    return bytes(out)


def monitor_fixture_jpeg(width=240, height=320):
    """生成一张带渐变与竖条纹的画面，便于肉眼确认缩放与方向是否正确。"""
    def pixel(x, y):
        stripe = 40 if (x // 12) % 2 else 0
        return min(255, int(30 + y * 180 / height) + stripe)
    return encode_gray(width, height, pixel)


if __name__ == "__main__":
    data = monitor_fixture_jpeg()
    with open("fixture-monitor.jpg", "wb") as handle:
        handle.write(data)
    print("bytes", len(data), "soi/eoi", data[:2].hex(), data[-2:].hex())
