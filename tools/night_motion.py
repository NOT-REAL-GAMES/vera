#!/usr/bin/env python3
"""Run at the repo root after building the chosen libraries in build/optim/NAME."""
import argparse
import csv
import hashlib
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

import numpy as np
from PIL import Image
from night_trials import AUTOMATIC, CLUSTERS, configure_trial, variant_path

W, H = 3440, 1440
FRAMES = 293  # 144 parity frames, 144 travel frames and five resets
SIZE = W * H * 8 * FRAMES
ROOT = Path("build/optim")
SOURCE = Path("tools/night_motion.cpp")
FIELDS = ("variant", "view", "frames", "mae", "rmse", "bias", "gt2_pct", "gt8_pct", "peak",
          "depth_mismatch", "edge_pixels", "base_edge_rms", "candidate_edge_rms", "edge_delta_pct", "adaptive_pass")


def library(name):
    if not re.fullmatch("[a-zA-Z0-9_.+-]+", name) or name in (".", ".."):
        raise ValueError(name)
    return (variant_path(name) / "libvera.so.0").resolve(strict=True)


def run(exe, variant, *files, **kw):
    paths = str(library(variant).parent) + os.pathsep + os.getenv("LD_LIBRARY_PATH", "")
    env = dict(os.environ, LD_LIBRARY_PATH=paths, OMP_NUM_THREADS=os.getenv("OMP_NUM_THREADS", "8"))
    configure_trial(env, variant)
    subprocess.run([exe, *files], check=True, env=env, **kw)


def capture(exe, variant, path):
    print("Capturing", variant, flush=True)
    run(exe, variant, path)
    if path.stat().st_size != SIZE:
        raise RuntimeError(f"Incomplete {variant} capture")


def cached_capture(exe, variant, path, cache, retain):
    if cache.is_file():
        if cache.stat().st_size != SIZE:
            raise RuntimeError(f"Invalid capture cache {cache}")
        print("Reusing", variant, cache, flush=True)
        return cache
    if retain:
        cache.parent.mkdir(parents=True, exist_ok=True)
    dest = cache.parent if retain else path.parent
    if shutil.disk_usage(dest).free < SIZE:
        raise RuntimeError(f"{dest} needs 11 GiB free per capture")
    if not retain:
        capture(exe, variant, path)
        return path
    with tempfile.TemporaryDirectory(dir=dest, prefix="vera-capture-") as tmp:
        raw = Path(tmp) / "frames"
        capture(exe, variant, raw)
        raw.chmod(0o600)
        raw.replace(cache)
    print("Saved", variant, cache, flush=True)
    return cache


def summarize(path, name):
    with path.open() as stream:
        rows = list(csv.DictReader(stream))
    if len(rows) != FRAMES:
        raise RuntimeError("Incomplete quality report")
    groups = {}
    stills = {}
    for i, row in enumerate(rows):
        reset = int(row["frame"]) < 0
        view = "reset" if reset else row["view"]
        groups.setdefault(view, []).append(row)
        if not reset:
            stills[view] = i
    output = []
    for view, subset in groups.items():
        def total(k):
            return sum(int(row[k]) for row in subset)
        n = total("pixels")
        edges = total("edge_pixels")
        ma = total("absolute") / (3*n)
        gt8 = 100 * total("over8") / n
        a = math.sqrt(total("base_temporal") / (3*max(1, edges)))
        b = math.sqrt(total("candidate_temporal") / (3*max(1, edges)))
        delta = 100 * (b/a - 1) if a else (math.inf if b else 0.)
        ok = total("depth_mismatch") == 0 and ma <= .5 and gt8 <= .1 and delta <= 2
        output.append((name, view, len(subset), ma, math.sqrt(total("squared") / (3*n)),
                       total("bias") / (3*n), 100*total("over2") / n, gt8,
                       max(int(row["max"]) for row in subset), total("depth_mismatch"), edges, a, b, delta, ok))
        print(f"{name} {view} MAE {ma:.4f} gt8 {gt8:.4f}% edge {delta:+.3f}% pass {ok}", flush=True)
    return output, stills


def snapshots(out, name, reference, candidate, stills):
    arrays = [np.memmap(p, dtype=np.uint8, mode="r", shape=(FRAMES, 2, H, W, 4)) for p in (reference, candidate)]
    for view, i in stills.items():
        a, b = [np.ascontiguousarray(frames[i, 0, :, :, :3]) for frames in arrays]
        for key, rgb in (("base", a), (name, b)):
            target = out / f"{view}-{key}.png"
            if key != "base" or not target.exists():
                Image.fromarray(rgb).save(target, compress_level=1)
        diff = np.minimum(255, 16*np.abs(a.astype(np.int16)-b)).astype(np.uint8)
        Image.fromarray(diff).save(out / f"{view}-{name}-diff16.png", compress_level=1)


def videos(out, name, reference, candidate):
    # Treat each depth record as the bottom half of a tall RGBA image.
    cmd = ["ffmpeg", "-v", "error", "-nostdin", "-y", "-filter_complex_threads", "4"]
    for raw in (reference, candidate):
        cmd += ["-f", "rawvideo", "-pix_fmt", "rgba", "-s", f"{W}x{2*H}", "-framerate", "120", "-i", raw]
    panes = []
    for index, label in enumerate(("Control", name)):
        panes.append(f"[{index}:v]crop={W}:{H}:0:0,scale=1720:720:flags=area,format=yuv420p,"
                     f"drawtext=text='{label}':x=18:y=18:fontsize=25:fontcolor=white:box=1:boxcolor=black@0.65[p{index}]")
    # Exclude reset frames, followed by 31 unrecorded warmup frames each.
    panes.append("[p0][p1]hstack,select='not(eq(n,0)+eq(n,33)+eq(n,66)+eq(n,99)+eq(n,148))',"
                 "setpts=N/(120*TB),split[normal][slow];[normal]fps=60[at60];[slow]setpts=4*PTS[at30]")
    cmd += ["-filter_complex", ";".join(panes)]
    for stream, hz, suffix in (("at60", "60", "1x"), ("at30", "30", "quarter")):
        cmd += ["-map", f"[{stream}]", "-r", hz, "-c:v", "libx264", "-threads", "4", "-preset",
                "veryfast", "-crf", "14", "-movflags", "+faststart", out / f"{name}-{suffix}.mp4"]
    subprocess.run(cmd, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("variants", nargs="+")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--reference", default="base")
    parser.add_argument("--scratch", type=Path, default=Path("/dev/shm"))
    parser.add_argument("--keep-reference", action="store_true")
    parser.add_argument("--cache-dir", type=Path,
                        help="Retain and reuse all captures here (11 GiB per variant, including the control)")
    parser.add_argument("--reference-file", type=Path, help="Reuse an explicit matching raw reference capture")
    parser.add_argument("--no-video", action="store_true")
    parser.add_argument("--metrics-only", action="store_true")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    reference_lib = library(args.reference)
    identity = hashlib.sha256()
    if args.reference in CLUSTERS or args.reference in AUTOMATIC:
        identity.update(args.reference.encode())
    for p in [SOURCE, reference_lib, Path("results/night/bistro.lights"), Path("build/bistro/exterior.vera")]:
        identity.update(str((p, p.stat().st_size, p.stat().st_mtime_ns)).encode())
    variants = {name: library(name) for name in args.variants}
    suffix = identity.hexdigest()[:20]
    cache = args.reference_file or (args.cache_dir or args.scratch) / f"vera-motion-{os.getuid()}-{suffix}"
    if args.reference_file and not cache.is_file():
        parser.error(f"Missing reference file {cache}")
    with (tempfile.TemporaryDirectory(dir=args.scratch, prefix="vera-night-") as work,
          tempfile.TemporaryDirectory(dir=ROOT, prefix="motion-bin-") as binaries):
        work = Path(work)
        exe = Path(binaries).resolve() / "night-motion"
        subprocess.run(["g++", "-O3", "-std=c++23", "-fopenmp", "-Iinclude", SOURCE, reference_lib, "-o", exe], check=True)
        reference = cached_capture(exe, args.reference, work / "reference", cache,
                                   args.keep_reference or args.cache_dir is not None)
        for name, lib in variants.items():
            binary = hashlib.sha256(lib.read_bytes()).hexdigest()[:16]
            candidate = (args.cache_dir or work) / f"{name}-{suffix}-{binary}.raw"
            raw = cached_capture(exe, name, work / "candidate", candidate, args.cache_dir is not None)
            report = args.out / f"{name}-frames.csv"
            with report.open("w") as stream:
                run(exe, args.reference, reference, raw, stdout=stream)
            scores, stills = summarize(report, name)
            with (args.out / f"{name}-summary.csv").open("w") as stream:
                writer = csv.writer(stream)
                writer.writerow(FIELDS)
                writer.writerows(scores)
            if not args.metrics_only:
                snapshots(args.out, name, reference, raw, stills)
                if not args.no_video:
                    videos(args.out, name, reference, raw)
            if args.cache_dir is None:
                raw.unlink()


if __name__ == "__main__":
    main()
