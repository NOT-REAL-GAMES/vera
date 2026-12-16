"""Pool two SER sweeps and compare the first sweep's RGB captures to compute.

python3 results/night/ser/report.py ROOT >ROOT/report.csv

ROOT and ROOT/reverse may list the same (view, mode) pairs in any order.
Each view must include compute. Pixel deltas use the native post-filter PNGs.
"""
import argparse
import csv
import math
from pathlib import Path
import statistics
import sys

import numpy as np
from PIL import Image

from bench import MODES, POSES, audit


def load(root):
    runs = {}
    with (root / "summary.csv").open() as f:
        for row in csv.DictReader(f):
            key = view, mode = row["view"], row["mode"]
            if view not in POSES or mode not in MODES or key in runs:
                raise ValueError(f"{root}: invalid or duplicate pair {key}")
            stem = root / f"{view}-{mode}"
            # Recheck camera, active renderer, sample rates, residency and timings
            # against the raw data before comparing the two runs.
            identity, stats = audit(stem)
            if row != {k: str(v) for k, v in stats.items()}:
                raise ValueError(f"{stem}: summary disagrees with the log or frame data")
            runs[key] = identity, stats, stem
    if not runs:
        raise ValueError(f"{root}: empty sweep")
    return runs


def read_rgb(stem):
    with Image.open(stem.with_suffix(".png")) as image:
        return np.asarray(image.convert("RGB"))


def differences(base, candidate):
    delta = np.abs(np.subtract(candidate, base, dtype=np.int16))
    mae = delta.mean()
    rmse = math.sqrt(np.square(delta, dtype=np.int32).mean())
    changed = 100 * np.any(delta > 2, axis=2).mean()
    return round(float(mae), 7), round(rmse, 7), round(float(changed), 7), int(delta.max())


def report(root):
    first, reverse = load(root), load(root / "reverse")
    if first.keys() != reverse.keys():
        raise ValueError(f"Different sweep pairs: {first.keys() ^ reverse.keys()}")
    identity = next(iter(first.values()))[0]
    rows = []
    for view in dict.fromkeys(view for view, _ in first):
        if (view, "compute") not in first:
            raise ValueError(f"{view}: no compute baseline")
        base = read_rgb(first[view, "compute"][2])
        control = first.get((view, "raygen"))
        plain = read_rgb(control[2]) if control else None
        for mode in MODES:
            key = view, mode
            if key not in first:
                continue
            left, a, image = first[key]
            right, b, other = reverse[key]
            if left != identity or right != identity or a["vram_bytes"] != b["vram_bytes"]:
                raise ValueError(f"{key}: inconsistent device, settings, scene, lights, build or memory")
            raw = []
            for stem in (image, other):
                with stem.with_suffix(".csv").open() as f:
                    raw.extend(csv.DictReader(f))
            n = len(raw)
            times = sorted(float(frame["interval_ms"]) for frame in raw)
            medians = [round(statistics.median(float(frame[k]) for frame in raw), 6)
                       for k in ("gpu_ms", "lighting_ms")]
            rgb = read_rgb(image)
            diff = differences(base, rgb) if mode != "compute" else (0, 0, 0, 0)
            vs_plain = differences(plain, rgb) if plain is not None else ("",) * 4
            rows.append([view, mode, a["fps"], b["fps"], round((a["fps"] + b["fps"]) / 2, 2),
                         times[math.ceil(.99 * n) - 1], 100 * sum(t <= 5 for t in times) / n,
                         100 * sum(t <= 1000 / 120 for t in times) / n, *medians, a["vram_bytes"], n, *diff, *vs_plain])
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(["view", "mode", "fps_first", "fps_reverse", "mean_fps", "p99_ms", "pct_le_5ms",
                     "pct_le_8.333ms", "gpu_median_ms", "lighting_median_ms", "vram_bytes", "frames",
                     "mae_rgb8", "rmse_rgb8", "any_gt2_pct", "max_rgb8",
                     "vs_raygen_mae", "vs_raygen_rmse", "vs_raygen_any_gt2_pct", "vs_raygen_max"])
    writer.writerows(rows)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    report(parser.parse_args().root)
