#!/usr/bin/env python3
"""Compare native RGB8 screenshots from Vera's forward, prepass and deferred paths."""

import argparse
import csv
from pathlib import Path
import subprocess
import sys
import tempfile

import numpy as np


def read_image(path):
    # vera-bench emits a P6 header without comments. Don't strip pixel bytes.
    with path.open("rb") as file:
        if file.readline().strip() != b"P6":
            raise ValueError(f"{path} is not a P6 image")
        width, height = map(int, file.readline().split())
        if file.readline().strip() != b"255":
            raise ValueError(f"{path} is not RGB8")
        pixels = np.fromfile(file, dtype=np.uint8).reshape(height, width, 3)
    if np.all(pixels == pixels[0, 0]):
        raise ValueError(f"{path} has only one color")
    return pixels


def compare(opts, name, reference, candidate, output=None):
    if reference.shape != candidate.shape:
        raise ValueError(f"{name} has mismatched dimensions")
    error = np.abs(np.subtract(reference, candidate, dtype=np.int16))
    worst = error.max(axis=2)
    mae = error.mean()
    bad = np.count_nonzero(worst > 8)
    fraction = bad / worst.size
    y, x = np.unravel_index(worst.argmax(), worst.shape)
    passed = mae <= opts.max_mae and fraction <= opts.max_fraction
    print(f"{'PASS' if passed else 'FAIL'} {name}  MAE={mae:.6f}  "
          f"changed={np.count_nonzero(worst)}  >8={bad}/{worst.size} ({fraction:.4%})  "
          f"max={worst[y,x]} at ({x},{y})", flush=True)
    if output:
        height, width = worst.shape
        with output.open("wb") as file:
            file.write(f"P6\n{width} {height}\n255\n".encode())
            np.minimum(8 * error, 255).astype(np.uint8).tofile(file)
    return passed


def capture(opts, directory, seconds, mask, mode):
    stem = directory / f"t{seconds:g}-rt{mask}-{mode}"
    image = Path(f"{stem}.ppm")
    report = Path(f"{stem}.csv")
    # A zero step selects the benchmark's default animated route. Use an
    # imperceptible step to keep the camera stationary during the last frames.
    args = [opts.bench, "--scene", opts.scene, "--time", seconds, "--step", 1e-12,
            "--width", opts.width, "--height", opts.height, "--fixed", "--rt", mask,
            "--warmup", opts.warmup, "--frames", 3, "--image", image, "--csv", report]
    args.append("--" + mode)
    if opts.gpu is not None:
        args += ["--gpu", opts.gpu]
    for feature in ("validate", "unculled", "compact"):
        if getattr(opts, feature):
            args.append("--" + feature)
    subprocess.run(list(map(str, args)), check=True, stdout=subprocess.DEVNULL)
    with report.open(newline="") as file:
        rows = list(csv.DictReader(file))
    fields = ("environment", "revision", "shadow", "reflection", "ao", "gi")
    states = {tuple(row[k] for k in fields) for row in rows}
    # Revision 1 is the route's startup proxy and can report zero misses
    # before the streaming worker publishes its first request.
    if (len(rows) != 3 or len(states) != 1 or
            any(int(row["missing"]) or int(row["revision"]) <= 1 for row in rows)):
        raise RuntimeError(f"{stem.name} did not settle. Increase --warmup")
    if any(int(row["mask"]) != mask or float(row["reconstruction_ms"]) != 0 for row in rows):
        raise RuntimeError(f"{stem.name} did not render at the requested native settings")
    return read_image(image), states.pop()


def run(opts, directory):
    success = True
    for seconds in opts.times:
        for mask in opts.masks:
            reference, state = capture(opts, directory, seconds, mask, "forward")
            for mode in opts.paths:
                candidate, actual = capture(opts, directory, seconds, mask, mode)
                name = f"t{seconds:g}-rt{mask}-{mode}"
                if actual != state:
                    raise RuntimeError(f"{name} scene or ray rates differ: {state} vs {actual}")
                diff = directory / f"{name}-diff.ppm" if opts.out else None
                success &= compare(opts, name, reference, candidate, diff)
    return success


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bench", type=Path, default=Path("build/vera-bench"))
    parser.add_argument("--scene", type=Path, default=Path("build/route.vera"))
    parser.add_argument("--gpu", type=int)
    parser.add_argument("--width", type=int, default=640)
    parser.add_argument("--height", type=int, default=360)
    parser.add_argument("--warmup", type=int, default=64)
    parser.add_argument("--times", type=float, nargs="+", default=[0, 12, 24, 35, 45])
    parser.add_argument("--masks", type=int, nargs="+", default=[0, 15])
    parser.add_argument("--paths", nargs="+", choices=("prepass", "deferred"),
                        default=["prepass", "deferred"])
    parser.add_argument("--validate", action="store_true")
    cull = parser.add_mutually_exclusive_group()
    cull.add_argument("--unculled", action="store_true")
    cull.add_argument("--compact", action="store_true")
    parser.add_argument("--max-mae", type=float, default=0.1, help="mean absolute RGB8 error")
    parser.add_argument("--max-fraction", type=float, default=0.0025,
                        help="allowed fraction of pixels exceeding 8 levels on any channel")
    parser.add_argument("--out", type=Path, help="retain PPMs, timing metadata and 8x error images")
    parser.add_argument("--pair", type=Path, nargs=2, help="compare two existing PPMs without rendering")
    opts = parser.parse_args()
    if opts.out:
        opts.out.mkdir(parents=True, exist_ok=True)
    if opts.pair:
        a, b = opts.pair
        return compare(opts, b.name, read_image(a), read_image(b),
                       opts.out / "diff.ppm" if opts.out else None)
    if opts.out:
        return run(opts, opts.out)
    with tempfile.TemporaryDirectory(prefix="vera-shading-") as tmp:
        return run(opts, Path(tmp))


if __name__ == "__main__":
    try:
        sys.exit(0 if main() else 1)
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as error:
        sys.exit(f"compare_shading: {error}")
