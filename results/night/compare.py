"""Audit night captures. Run with [results directory [view ...]] to regenerate comparison.csv."""
import csv
import math
import os
from pathlib import Path
import re
import statistics
import struct
import sys


gi = os.getenv("BISTRO_COMPARE_GI") == "1"
modes = ("di", "fast") if gi else ("base", "di")
history = 2 * 32 * 1720 * 720 if gi else 2 * 16 * 3440 * 1440


def audit(stem, mode):
    with stem.with_suffix(".png").open("rb") as f:
        header = f.read(24)
        if header[:8] != b"\x89PNG\r\n\x1a\n" or struct.unpack(">II", header[16:]) != (3440, 1440):
            raise ValueError(f"{stem}: expected native 3440x1440 PNG")
    log = stem.with_suffix(".log").read_text()
    lines = log.splitlines()
    device, _, settings = lines[0].partition(" 3440x1440 ")
    config = dict(item.split("=", 1) for item in settings.split())
    if not (
        " driver=" in device and config.pop("restir_di") == str(int(mode != "base"))
        and config["pipeline"] == "deferred" and config["scale"] == "100"
        and config["temporal"] == "4" and config["jitter"] == "1"
        and config.pop("full_rate_gi") == ("fast" if mode == "fast" else "shared")
        and config.pop("rt_override") == ("restir-fast" if mode == "fast" else "none")
        and config.get("di_reference", "0") == "0"
        and int(config["lights"]) > 0 and f'rig_count={config["lights"]}' in log.split()
    ):
        raise ValueError(f"{stem}: unexpected lighting, device or pipeline")
    camera = next(line for line in lines if line.startswith("camera=--eye "))
    hashes = re.findall(r"\b(lights|scene|libvera|bench)_sha256=([0-9a-f]{64})\b", log)
    if sorted(key for key, value in hashes) != ["bench", "libvera", "lights", "scene"]:
        raise ValueError(f"{stem}: missing build or input hashes")
    summary = dict(item.split("=", 1) for item in lines[1].split() if "=" in item)
    with stem.with_suffix(".csv").open() as f:
        rows = list(csv.DictReader(f))
    if not rows or len(rows) != int(config["frames"]):
        raise ValueError(f"{stem}: inconsistent frame count")
    vram = int(rows[0]["vram"])
    for i, row in enumerate(rows):
        if not (
            row["work"] == "world" and row["path"] == "indexed" and row["run"] == "1"
            and int(row["frame"]) == i and row["mask"] == "15"
            and all(float(row[k]) == 1 for k in ("shadow", "reflection", "ao", "gi"))
            and row["revision"] == "1" and int(row["bytes_read"]) == 1152313416
            and row["missing"] == row["upload_failures"] == "0"
            and int(row["as_bytes"]) > 0 and int(row["vram"]) == vram
            and 0 < float(row["lighting_ms"]) <= float(row["gpu_ms"]) < math.inf
            and 0 < float(row["interval_ms"]) < math.inf
        ):
            raise ValueError(f"{stem}: invalid workload, timing, residency or rates at frame {i}")
    intervals = sorted(float(r["interval_ms"]) for r in rows)
    p99 = intervals[math.ceil(0.99 * len(rows)) - 1]
    within = sum(t <= 1000 / 120 for t in intervals)
    if abs(p99 - float(summary["p99"])) > 0.0001 or summary["misses"] != f"{len(rows)-within}/{len(rows)}":
        raise ValueError(f"{stem}: inconsistent p99 or 120 FPS misses")
    medians = [round(statistics.median(float(r[k]) for r in rows), 4)
               for k in ("gpu_ms", "lighting_ms", "visibility_ms", "reconstruction_ms", "cpu_ms")]
    stats = [*medians, round(p99, 4), sum(t <= 5 for t in intervals), within, len(rows), config["warmup"]]
    return (device, config, hashes), camera, float(summary["fps"]), vram, stats


root = Path(sys.argv[1] if len(sys.argv) > 1 else os.getenv("BISTRO_RESULTS", "build/night/results"))
views = sys.argv[2:] or ["corner", "street", "canopy", "travel"]
writer = csv.writer(sys.stdout, lineterminator="\n")
writer.writerow(["view", "mode", "lights", "fps", "vs_base_percent", "gpu_median_ms", "lighting_median_ms",
                 "visibility_median_ms", "reconstruction_median_ms", "cpu_median_ms", "p99_ms",
                 "frames_le_5ms", "frames_le_8.33ms", "frames", "warmup", "vram_bytes"])
reference = None
for view in views:
    for mode in modes:
        settings, camera, fps, vram, stats = audit(root / f"{view}-{mode}", mode)
        if reference is None:
            reference = settings
        if reference != settings:
            raise ValueError(f"{view}-{mode}: device, configuration, rig, pack or renderer changed")
        if mode == modes[0]:
            base_camera, base_fps, base_vram = camera, fps, vram
        elif camera != base_camera or vram - base_vram != history:
            raise ValueError(f"{view}: expected identical camera and {history} additional history bytes")
        change = round(100 * (fps / base_fps - 1), 1)
        writer.writerow([view, mode, settings[1]["lights"], fps, change, *stats, vram])
