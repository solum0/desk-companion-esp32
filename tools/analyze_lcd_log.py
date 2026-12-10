"""汇总预览提交、LCD DMA 完成统计与串口异常，保留原始采样窗口。"""
import argparse
import json
from pathlib import Path
import re
import statistics

PREVIEW = re.compile(r'I \((\d+)\).*Preview .*: (\d+\.\d+) fps; avg get=(\d+) ms convert=(\d+) ms lock=(\d+) ms')
LCD = re.compile(r'I \((\d+)\).*LCD completed: full=(\d+) \((\d+\.\d+) fps\) chunks=(\d+) pixels=(\d+); avg handler=(\d+) us transfer=(\d+) us/chunk errors=(\d+); window=(\d+) us')
HEAP = re.compile(r'LVGL heap: used=(\d+) peak=(\d+) free=(\d+) largest=(\d+); internal free=(\d+) DMA largest=(\d+)')
STAGES = re.compile(r'I \((\d+)\).*LCD stages: work=(\d+) us/chunk wait=(\d+) us/chunk gap=(\d+) us/gap full=(\d+) us; interval n=(\d+) avg=(\d+) min=(\d+) max=(\d+) us')


def summarize(rows, key):
    values = [row[key] for row in rows]
    if not values:
        return None
    return {"min": min(values), "mean": statistics.mean(values),
            "median": statistics.median(values), "max": max(values)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--start-ms", type=int, default=0)
    parser.add_argument("--end-ms", type=int, default=2**32)
    args = parser.parse_args()
    text = args.log.read_text(encoding="utf-8", errors="replace")
    preview, lcd, heap, stages = [], [], [], []
    for line in text.splitlines():
        match = PREVIEW.search(line)
        if match:
            t, fps, capture, convert, lock = match.groups()
            if args.start_ms <= int(t) <= args.end_ms:
                preview.append(dict(ms=int(t), fps=float(fps), get_ms=int(capture),
                                    convert_ms=int(convert), lock_ms=int(lock)))
        match = LCD.search(line)
        if match:
            t, full, fps, chunks, pixels, handler, transfer, errors, window = match.groups()
            if args.start_ms <= int(t) <= args.end_ms:
                lcd.append(dict(ms=int(t), full=int(full), fps=float(fps), chunks=int(chunks),
                                pixels=int(pixels), handler_us=int(handler), transfer_us=int(transfer),
                                errors=int(errors), window_us=int(window)))
        match = HEAP.search(line)
        if match:
            heap.append(dict(zip(["used", "peak", "free", "largest", "internal_free", "dma_largest"],
                                 map(int, match.groups()))))
        match = STAGES.search(line)
        if match:
            values = list(map(int, match.groups()))
            if args.start_ms <= values[0] <= args.end_ms:
                stages.append(dict(zip(["ms", "work_us", "wait_us", "gap_us", "full_us",
                                        "intervals", "interval_avg_us", "interval_min_us", "interval_max_us"], values)))
    duration_us = sum(row["window_us"] for row in lcd)
    result = {
        "log": str(args.log), "selected_range_ms": [args.start_ms, args.end_ms],
        "preview_windows": len(preview), "preview_fps": summarize(preview, "fps"),
        "get_ms": summarize(preview, "get_ms"), "convert_ms": summarize(preview, "convert_ms"),
        "lock_ms": summarize(preview, "lock_ms"), "lcd_windows": len(lcd),
        "lcd_completed_full": sum(row["full"] for row in lcd),
        "lcd_window_duration_us": duration_us,
        "lcd_completed_fps": sum(row["full"] for row in lcd) * 1e6 / duration_us if duration_us else None,
        "lcd_handler_us": summarize(lcd, "handler_us"),
        "lcd_transfer_us_per_chunk": summarize(lcd, "transfer_us"),
        "lcd_submit_errors": sum(row["errors"] for row in lcd),
        "lcd_work_us_per_chunk": summarize(stages, "work_us"),
        "lcd_wait_us_per_chunk": summarize(stages, "wait_us"),
        "lcd_gap_us_between_chunks": summarize(stages, "gap_us"),
        "lcd_full_latency_us": summarize(stages, "full_us"),
        "lcd_full_interval_us": {
            "min": min((row["interval_min_us"] for row in stages if row["intervals"]), default=None),
            "max": max((row["interval_max_us"] for row in stages if row["intervals"]), default=None),
            "mean": sum(row["interval_avg_us"] * row["intervals"] for row in stages) /
                    sum(row["intervals"] for row in stages) if sum(row["intervals"] for row in stages) else None,
        },
        "whole_log_lvgl_peak_bytes": max((row["peak"] for row in heap), default=None),
        "whole_log_lvgl_free_min_bytes": min((row["free"] for row in heap), default=None),
        "whole_log_internal_free_min_bytes": min((row["internal_free"] for row in heap), default=None),
        "whole_log_errors": {name: text.count(name) for name in
                             ["EV-EOF-OVF", "EV-VSYNC-OVF", "FB-SIZE", "FB-OVF",
                              "DMA overflow", "FBQ-SND", "Failed to get frame: timeout",
                              "Fast RGB565 capture timed out", "OV3660 preview PLL setup failed",
                              "Microphone DMA gap", "Guru Meditation", "panic",
                              "LCD flush failed", "Playback PCM wait timeout"]},
        "preview_samples": preview, "lcd_samples": lcd, "stage_samples": stages,
    }
    if args.output:
        args.output.write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    compact = {key: value for key, value in result.items() if not key.endswith("_samples")}
    print(json.dumps(compact, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
