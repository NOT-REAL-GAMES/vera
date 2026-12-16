"""Audit measured native shared, strict and fast runs. Usage: compare.py [directory [view ...]]."""
import csv
import os
import re
import statistics
import struct
import sys
from pathlib import Path


def read_run(stem, mode):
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
    option, active = ("none", "shared") if mode == "shared" else ("restir-fast", "fast")
    if f"rt_override={option}" not in log.split() or f"full_rate_gi={active}" not in log.split():
        raise ValueError(f"{stem}: unexpected renderer option or GI fallback")
    build = re.search(rf"^variant={mode} libvera_sha256=([0-9a-f]{{64}})$", log, re.MULTILINE)
    if not build:
        raise ValueError(f"{stem}: missing renderer library identifier")
    with stem.with_suffix(".csv").open() as f:
        rows = list(csv.DictReader(f))
    if not rows or len(rows) != int(config[2]):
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
            raise ValueError(f"{stem}: invalid workload, timing, residency or sample rate at frame {i}")
    intervals = sorted(float(row["interval_ms"]) for row in rows)
    p99 = intervals[(99 * len(rows) + 99) // 100 - 1]
    if abs(p99 - float(re.search(r" p99=([.\d]+)", log)[1])) > 0.0001:
        raise ValueError(f"{stem}: p99 differs from log")
    within = sum(x <= 1000 / 120 for x in intervals)
    if f"misses={len(rows) - within}/{len(rows)}" not in log.split():
        raise ValueError(f"{stem}: 120 FPS miss count differs from log")
    medians = [round(statistics.median(float(r[k]) for r in rows), 3) for k in ("gpu_ms", "lighting_ms")]
    fps = float(re.search(r" fps=([.\d]+)", log)[1])
    stats = [*medians, round(p99, 3), sum(x <= 5 for x in intervals), within]
    return config.groups(), build[1], fps, vram, stats


root = Path(sys.argv[1] if len(sys.argv) > 1 else os.getenv("BISTRO_RESULTS", "build/visibility/results"))
views = sys.argv[2:] or ["corner", "street", "canopy", "travel"]
modes = ("shared", "strict", "fast")
writer = csv.writer(sys.stdout, lineterminator="\n")
writer.writerow(["view", "path", "fps", "gain_vs_strict_percent", "gain_vs_shared_percent", "gpu_median_ms",
                 "lighting_median_ms", "p99_ms", "frames_le_5ms", "frames_le_8.33ms", "frames", "warmup",
                 "vram_bytes"])
expected = None
libraries = {}
for view in views:
    runs = {mode: read_run(root / f"{view}-{mode}", mode) for mode in modes}
    shared, strict = runs["shared"], runs["strict"]
    if shared[1] != runs["fast"][1] or shared[1] == strict[1]:
        raise ValueError(f"{view}: shared and fast must use the same library and strict must use the earlier one")
    for mode, (config, digest, fps, vram, stats) in runs.items():
        if expected is None:
            expected = config
        if config != expected:
            raise ValueError(f"{view}-{mode}: device, frame count or warmup changed")
        if libraries.setdefault(mode, digest) != digest:
            raise ValueError(f"{view}-{mode}: renderer library changed across views")
        if mode != "shared" and vram - shared[3] != 2 * 32 * 1720 * 720:
            raise ValueError(f"{view}-{mode}: expected two 32-byte records per 2 × 2 block")
        gains = [round(100 * (fps / other[2] - 1), 1) for other in (strict, shared)]
        writer.writerow([view, mode, fps, *gains, *stats, *config[1:], vram])
