"""Audit native Bistro runs. Usage: compare.py [--fast] [directory [view ...]]."""
import argparse
import csv
import os
import re
import statistics
import struct
import sys
from pathlib import Path


def read_run(stem, require_active):
    with stem.with_suffix(".png").open("rb") as f:
        header = f.read(24)
        if header[:8] != b"\x89PNG\r\n\x1a\n" or struct.unpack(">II", header[16:]) != (3440, 1440):
            raise ValueError(f"{stem}: expected native 3440x1440 PNG")
    log = stem.with_suffix(".log").read_text()
    config = re.search(
        r"(.+ driver=\d+) 3440x1440 frames=(\d+) warmup=(\d+) pipeline=deferred scale=100 temporal=4 jitter=1",
        log,
    )
    if not config:
        raise ValueError(f"{stem}: unexpected device or pipeline configuration")
    expected_mode = stem.name.rsplit("-", 1)[1]
    override = {"shared": "none", "restir": "restir-gi", "fast": "restir-fast"}[expected_mode]
    if f"rt_override={override}" not in log.split():
        raise ValueError(f"{stem}: incorrect renderer option")
    # The archived two-way run predates active-path logging. Require it on all three-way runs.
    if (require_active or "full_rate_gi=" in log) and f"full_rate_gi={expected_mode}" not in log.split():
        raise ValueError(f"{stem}: unexpected GI fallback")
    device, count, warmup = config.groups()
    with stem.with_suffix(".csv").open() as f:
        rows = list(csv.DictReader(f))
    if not rows or len(rows) != int(count):
        raise ValueError(f"{stem}: frame count differs from log")
    vram = int(rows[0]["vram"])
    for i, row in enumerate(rows):
        if not (
            row["work"] == "world" and row["path"] == "indexed" and row["run"] == "1"
            and int(row["frame"]) == i and row["mask"] == "15"
            and all(float(row[k]) == 1 for k in ("shadow", "reflection", "ao", "gi"))
            and row["revision"] == "1" and int(row["bytes_read"]) == 1152313416
            and row["missing"] == row["upload_failures"] == "0"
            and int(row["as_bytes"]) > 0 and int(row["vram"]) == vram
            and 0 < float(row["lighting_ms"]) <= float(row["gpu_ms"])
            and float(row["interval_ms"]) > 0
        ):
            raise ValueError(f"{stem}: unexpected workload, timing, residency or sample rate at frame {i}")
    intervals = sorted(float(row["interval_ms"]) for row in rows)
    p99 = intervals[(99 * len(rows) + 99) // 100 - 1]
    if abs(p99 - float(re.search(r" p99=([.\d]+)", log)[1])) > 0.0001:
        raise ValueError(f"{stem}: p99 differs from log")
    fast = sum(x <= 5 for x in intervals)
    within = sum(x <= 1000 / 120 for x in intervals)
    if f"misses={len(rows) - within}/{len(rows)}" not in log:
        raise ValueError(f"{stem}: 120 FPS miss count differs from log")
    medians = [round(statistics.median(float(r[k]) for r in rows), 3) for k in ("gpu_ms", "lighting_ms")]
    fps = float(re.search(r" fps=([.\d]+)", log)[1])
    return (device, count, warmup), fps, vram, [*medians, round(p99, 3), fast, within]


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--fast", action="store_true", help="include the 2 × 2 reservoir experiment")
parser.add_argument("directory", nargs="?", type=Path)
parser.add_argument("views", nargs="*")
args = parser.parse_args()
default = "build/restir/fast" if args.fast else "build/restir/results"
root = args.directory or Path(os.getenv("BISTRO_RESULTS", default))
views = args.views or ["corner", "street", "canopy", "travel"]
modes = ("shared", "restir", "fast") if args.fast else ("shared", "restir")
reservoirs = {"restir": 3440 * 1440, "fast": 1720 * 720}
writer = csv.writer(sys.stdout, lineterminator="\n")
writer.writerow(["view", "path", "fps", "gain_percent", "gpu_median_ms", "lighting_median_ms", "p99_ms",
                 "frames_le_5ms", "frames_le_8.33ms", "frames", "warmup", "vram_bytes"])
expected = None
for view in views:
    for mode in modes:
        config, fps, vram, stats = read_run(root / f"{view}-{mode}", args.fast)
        if expected is None:
            expected = config
        if config != expected:
            raise ValueError(f"{view}-{mode}: device, frame count or warmup changed")
        if mode == "shared":
            baseline, base_vram = fps, vram
        elif vram - base_vram != 2 * 32 * reservoirs[mode]:
            raise ValueError(f"{view}-{mode}: unexpected ReSTIR reservoir allocation. Check for fallback")
        writer.writerow([view, mode, fps, round(100 * (fps / baseline - 1), 1), *stats, *config[1:], vram])
