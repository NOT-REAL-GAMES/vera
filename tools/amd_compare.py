#!/usr/bin/env python3
"""Capture AMD Bistro at KRU Performance and compare matching 1280 × 800 RGBA8 sequences.

Capture the full-rate build first with --label full, then pass --label sparse
--sparse-rt --reference full using the same view, frame count and warmup.
"""
import argparse
import csv
import os
from pathlib import Path
import re
import shlex
import subprocess

import numpy as np

from amd_bistro import SETTINGS, add_sparse_option, matches_sparse
from night_trials import POSES, SCENE, digest

W, H = 1280, 800


def capture(args, raw, log):
    bench = args.build / "vera-bench"
    cmd = [bench, "--gpu", args.gpu, "--scene", SCENE, *SETTINGS.split(), "--fixed",
           "--warmup", args.warmup, "--frames", args.frames, *POSES[args.view].split(),
           "--video-raw", raw, "--video-stride", 1]
    if args.sparse_rt:
        cmd += ["--sparse-rt", args.sparse_rt]
    cmd = list(map(str, cmd))
    env = dict(os.environ, LC_ALL="C", VERA_TRACE_PROFILE="1")
    env["LD_LIBRARY_PATH"] = os.pathsep.join(filter(None, (str(args.build.resolve()), env.get("LD_LIBRARY_PATH"))))
    raw.parent.mkdir(parents=True, exist_ok=True)
    with log.open("w") as stream:
        print("sha256", *(f"{f.name}={digest(f)}" for f in (bench, args.build / "libvera.so.0", SCENE)), file=stream)
        print(shlex.join(cmd), file=stream, flush=True)
        run = subprocess.run(cmd, env=env, stdout=stream, stderr=subprocess.STDOUT)
    text = log.read_text()
    header = next((line for line in text.splitlines() if " driver=" in line and " frames=" in line), "")
    required = {"1280x800", f"frames={args.frames}", f"warmup={args.warmup}",
                "pipeline=deferred", "scale=33", "temporal=1", "jitter=1"}
    config = dict(t.split("=", 1) for t in header.split() if "=" in t)
    if (run.returncode or not re.search(r"\b(AMD|RADV)\b", header, re.I)
            or not required <= set(header.split()) or not matches_sparse(config, args.sparse_rt)
            or f"untimed RGBA8 frames={args.frames}" not in text.splitlines()):
        raise RuntimeError(f"Check capture settings in {log}\n{text[-1200:]}")


def sequence(path, frames):
    if path.stat().st_size != frames * H * W * 4:
        raise ValueError(f"Expected {frames} RGBA8 frames at {W} × {H} in {path}")
    return np.memmap(path, mode="r", dtype=np.uint8, shape=(frames, H, W, 4))[..., :3]


def measure(frames, reference, stationary):
    total = np.zeros((H, W), dtype=np.float64)
    squares = np.zeros_like(total)
    previous = None
    error = temporal = 0
    for i, rgb in enumerate(frames):
        r, g, b = np.moveaxis(rgb, -1, 0)
        y = .2126*r + .7152*g + .0722*b
        total += y
        if stationary:
            squares += y*y
        if reference is not None:
            # The difference between successive signed residuals measures
            # how closely the frame-to-frame changes follow the reference.
            residual = np.subtract(rgb, reference[i], dtype=np.int16)
            error += np.abs(residual).sum()
            if previous is not None:
                temporal += np.abs(residual-previous).sum()
            previous = residual
    total /= len(frames)
    result = dict(mean_luma=total.mean())
    if stationary:
        result["mean_temporal_std"] = np.sqrt(np.maximum(0, squares/len(frames)-total*total)).mean()
    if reference is not None:
        result["rgb_mae"] = error / frames.size
        result["temporal_mae"] = temporal / ((len(frames)-1)*H*W*3)
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--build", type=Path, default=Path("build"))
    p.add_argument("--gpu", type=int, default=1)
    p.add_argument("--out", type=Path, default=Path("build/amd-bistro"))
    p.add_argument("--raw", type=Path, required=True)
    p.add_argument("--label", required=True)
    p.add_argument("--reference", help="Full-rate capture label in the same raw directory")
    p.add_argument("--view", choices=("corner", "travel"), default="corner")
    p.add_argument("--warmup", type=int, default=60)
    p.add_argument("--frames", type=int, default=120)
    add_sparse_option(p)
    p.add_argument("--analyze-only", action="store_true", help="Read existing raw files without running Vera")
    args = p.parse_args()
    if args.gpu < 0 or args.frames < 2 or args.warmup < 0:
        p.error("Expected at least two frames, nonnegative warmup and GPU index")
    if any(not re.fullmatch(r"[A-Za-z0-9_+.-]+", s) for s in (args.label, args.reference) if s is not None):
        p.error("Use filename-safe labels")
    if args.label == args.reference:
        p.error("Use distinct capture and reference labels")
    stem = f"{args.label}-{args.view}"
    if args.sparse_rt and args.sparse_rt != "5x4":
        stem += f"-{args.sparse_rt}"
    raw = args.raw / (stem + ".rgba")
    args.out.mkdir(parents=True, exist_ok=True)
    ref = sequence(args.raw / f"{args.reference}-{args.view}.rgba", args.frames) if args.reference else None
    if not args.analyze_only:
        capture(args, raw, args.out / (stem + "-capture.log"))
    stats = measure(sequence(raw, args.frames), ref, args.view == "corner")
    row = dict(label=args.label, view=args.view, frames=args.frames, reference=args.reference, **stats)
    with (args.out / (stem + "-quality.csv")).open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=row)
        writer.writeheader()
        writer.writerow(row)
    print(stem, *(f"{k}={v:.5f}" for k, v in stats.items()))


if __name__ == "__main__":
    main()
