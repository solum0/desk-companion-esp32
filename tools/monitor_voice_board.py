"""记录实机语音测试日志；默认保留设备状态，不复位。"""
import argparse
import pathlib
import re
import sys
import time

import serial


def clean_line(line):
    line = re.sub(r"\x1b\[[0-9;]*m", "", line)
    line = re.sub(r'("(?:token|password|secret|authorization)"\s*:\s*")[^"]*',
                  r'\1[REDACTED]', line, flags=re.IGNORECASE)
    line = re.sub(r"(Vision Token:\s*)\S+", r"\1[REDACTED]", line)
    return re.sub(r"^(Authorization:\s*).*$", r"\1[REDACTED]", line,
                  flags=re.IGNORECASE)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    parser.add_argument("--log", required=True)
    parser.add_argument("--reset", action="store_true")
    parser.add_argument("--reset-on-ota-progress", type=int, choices=range(10, 100, 10),
                        help="故障验证：在指定下载百分比复位一次，验证中断后仍启动旧固件。")
    parser.add_argument("--seconds", type=float, default=0,
                        help="采集时长，0 表示持续监控；到时自动关闭串口。")
    args = parser.parse_args()
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    path = pathlib.Path(args.log)
    path.parent.mkdir(parents=True, exist_ok=True)
    # 已存在的串口日志也去除协议凭据，方便后续分享和分析。
    if path.exists():
        text = path.read_text(encoding="utf-8", errors="replace")
        path.write_text("\n".join(clean_line(x) for x in text.splitlines()) + "\n",
                        encoding="utf-8")
    # 先设置控制线再打开端口，避免 pyserial 默认 DTR/RTS 导致 USB-JTAG 复位。
    port = serial.Serial(None, 115200, timeout=0.5)
    port.dtr = False
    port.rts = False
    port.port = args.port
    port.open()
    with port, path.open(
        "a", encoding="utf-8", buffering=1
    ) as log:
        # 原生 USB Serial/JTAG 的 CDC 控制台需要 DTR；RTS 保持释放，避免复位。
        port.dtr = True
        port.rts = False
        if args.reset:
            from esptool.reset import HardReset
            port.dtr = False
            HardReset(port, uses_usb=True)()
            port.dtr = True
        print(f"Monitoring {args.port}; log: {path}", flush=True)
        pending = b""
        ota_reset_done = False
        deadline = time.monotonic() + args.seconds if args.seconds > 0 else None
        try:
            while deadline is None or time.monotonic() < deadline:
                pending += port.read(max(1, port.in_waiting))
                while b"\n" in pending:
                    raw, pending = pending.split(b"\n", 1)
                    line = clean_line(raw.decode("utf-8", errors="replace").rstrip("\r"))
                    log.write(line + "\n")
                    print(line, flush=True)
                    if (args.reset_on_ota_progress is not None and not ota_reset_done and
                            "OTA_DOWNLOAD version=" in line and
                            f"progress={args.reset_on_ota_progress}%" in line):
                        from esptool.reset import HardReset
                        ota_reset_done = True
                        marker = f"HOST_TEST: reset during OTA at {args.reset_on_ota_progress}%"
                        log.write(marker + "\n")
                        print(marker, flush=True)
                        port.dtr = False
                        HardReset(port, uses_usb=True)()
                        port.dtr = True
                        pending = b""
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
