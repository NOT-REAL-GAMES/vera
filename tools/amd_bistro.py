#!/usr/bin/env python3
"""Time one AMD Bistro configuration from the Vera root at 1280 × 800 with KRU Performance.

Use a distinct --label for each build or trial. The 60 FPS deadline is evaluated
from completion intervals, independently of vera-bench's adaptive budget.
"""
import argparse
import csv
import math
import os
from pathlib import Path
import re
import shlex
import statistics
import subprocess

from night_trials import POSES, SCENE, digest


SETTINGS = "--resident --daylight --deferred --compact --width 1280 --height 800 --scale 33 --temporal 1 --jitter --rt 15"
EFFECTS = ("shadow", "reflection", "ao", "gi")
STAGES = ("cpu_ms", "setup_ms", "ray_build_ms", "visibility_ms", "lighting_ms",
          "glass_ms", "reconstruction_ms", "delivery_ms")
DEADLINE = 1000 / 60


def add_sparse_option(parser):
    parser.add_argument("--sparse-rt", nargs="?", const="5x4", choices=("5x4", "2x4", "2x2"),
                        help="Trace all four effects once per input block (default 5x4)")


def matches_sparse(config, grid):
    return (config.get("sparse_rt") == "1") == bool(grid) and config.get("sparse_grid") == grid


def mode(args):
    if args.sparse_rt:
        return "sparse" if args.sparse_rt == "5x4" else f"sparse-{args.sparse_rt}"
    return "adaptive" if args.adaptive else "fixed"


def summarize(args, text, rows):
    header = next((line for line in text.splitlines() if " driver=" in line and " frames=" in line), "")
    device = header.partition(" driver=")[0]
    if not re.search(r"\b(AMD|RADV)\b", device, re.I):
        raise ValueError(f"Expected an AMD device at --gpu {args.gpu}, got {device!r}")
    required = {"1280x800", f"frames={args.frames}", f"warmup={args.warmup}",
                "pipeline=deferred", "scale=33", "temporal=1", "jitter=1"}
    if not required <= set(header.split()) or len(rows) != args.frames:
        raise ValueError(f"Unexpected renderer settings or incomplete run ({len(rows)} rows): {header}")
    config = dict(t.split("=", 1) for t in header.split() if "=" in t)
    if not matches_sparse(config, args.sparse_rt):
        raise ValueError(f"Unexpected sparse RT setting: {header}")
    if args.sparse_rt:
        # Partial blocks at the right and bottom still schedule one site each.
        sx, sy = map(int, args.sparse_rt.split("x"))
        expected = math.ceil(427 / sx) * math.ceil(267 / sy) / (427 * 267)
    fps = re.search(r"^world indexed mask=15 run=1 fps=([\d.]+)", text, re.M)
    if not fps:
        raise ValueError("Missing host throughput for all four RT effects")
    for i, r in enumerate(rows):
        rates = [float(r[k]) for k in EFFECTS]
        if args.sparse_rt:
            valid_rates = all(abs(rate - expected) < 1e-7 for rate in rates)
        elif args.adaptive:
            valid_rates = all(0 < rate <= 1 for rate in rates)
        else:
            valid_rates = all(rate == 1 for rate in rates)
        if not (r["work"] == "world" and r["mask"] == "15" and int(r["frame"]) == i
                and valid_rates
                and r["missing"] == r["upload_failures"] == "0" and r["revision"] == "1"
                and int(r["as_bytes"]) > 0 and int(r["bytes_read"]) > 0
                and all(0 <= float(r[k]) < math.inf for k in STAGES)
                and all(0 < float(r[k]) < math.inf for k in ("interval_ms", "gpu_ms", "reconstruction_ms"))):
            raise ValueError(f"Invalid RT rates, residency or timings on frame {i}")

    out = dict(label=args.label, view=args.view, mode=mode(args),
               gpu=args.gpu, device=device, driver=config["driver"], full_rate_gi=config.get("full_rate_gi", "n/a"),
               input="427x267", output="1280x800", denoise=config.get("denoise", "0"),
               warmup=args.warmup, frames=len(rows), wall_fps=float(fps[1]),
               completion_fps=round(1000 / statistics.mean(float(r["interval_ms"]) for r in rows), 3),
               bench_budget_ms=rows[0]["budget_ms"])
    for name, key in (("completion", "interval_ms"), ("gpu", "gpu_ms")):
        times = sorted(float(r[key]) for r in rows)
        within = sum(ms <= DEADLINE for ms in times)
        out[name + "_median_ms"] = round(statistics.median(times), 6)
        out[name + "_p99_ms"] = times[math.ceil(.99 * len(times)) - 1]
        out[name + "_within_60"] = within
        out[name + "_within_60_pct"] = round(100 * within / len(times), 3)
    for key in STAGES:
        out["median_" + key] = round(statistics.median(float(r[key]) for r in rows), 6)
    for key in EFFECTS:
        rates = [float(r[key]) for r in rows]
        out["mean_" + key] = round(statistics.mean(rates), 6)
        out["min_" + key] = min(rates)
    return out


def write_summary(path, result):
    # Repeating a label replaces its corresponding raw CSV and summary row.
    records = []
    if path.exists():
        with path.open(newline="") as stream:
            records = [r for r in csv.DictReader(stream)
                       if any(r[k] != result[k] for k in ("label", "view", "mode"))]
    with path.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=result)
        writer.writeheader()
        writer.writerows([*records, result])


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--build", type=Path, default=Path("build"))
    p.add_argument("--gpu", type=int, default=1)
    p.add_argument("--out", type=Path, default=Path("build/amd-bistro"))
    p.add_argument("--label", required=True, help="Build or trial name")
    p.add_argument("--frames", type=int, default=300)
    p.add_argument("--warmup", type=int, default=60)
    p.add_argument("--view", choices=("corner", "street", "travel"), default="corner")
    rates = p.add_mutually_exclusive_group()
    rates.add_argument("--adaptive", action="store_true", help="Let vera-bench adjust ray rates")
    add_sparse_option(rates)
    p.add_argument("--image", action="store_true", help="Render one extra untimed PPM at the final pose")
    p.add_argument("--extra", nargs=argparse.REMAINDER, default=[], help="Additional vera-bench arguments")
    args = p.parse_args()
    if not re.fullmatch(r"[A-Za-z0-9_+.-]+", args.label):
        p.error("Use a filename-safe label")
    if args.gpu < 0 or args.warmup < 0 or args.frames < (2 if args.view == "travel" else 1):
        p.error("Invalid GPU index, warmup or frame count")
    reserved = {"--gpu", "--scene", "--warmup", "--frames", "--fixed", "--sparse-rt", "--repeat", "--image", "--csv",
                "--all-effects", "--eye", "--target", "--dolly", "--step", "--time", "--rt"}
    if reserved.intersection(args.extra):
        p.error("--extra cannot override the camera, device, RT mask or timing and capture options")
    args.out.mkdir(parents=True, exist_ok=True)
    stem = f"{args.label}-{args.view}-{mode(args)}"
    log = args.out / (stem + ".log")
    raw = args.out / (stem + ".csv")
    bench = args.build / "vera-bench"
    cmd = [bench, "--gpu", args.gpu, "--scene", SCENE, *SETTINGS.split(),
           "--warmup", args.warmup, "--frames", args.frames, *POSES[args.view].split(), "--csv", raw]
    if not args.adaptive:
        cmd.append("--fixed")
    if args.sparse_rt:
        cmd += ["--sparse-rt", args.sparse_rt]
    if args.image:
        cmd += ["--image", args.out / (stem + ".ppm")]
    cmd = list(map(str, [*cmd, *args.extra]))
    env = dict(os.environ, LC_ALL="C", VERA_TRACE_PROFILE="1")
    env["LD_LIBRARY_PATH"] = os.pathsep.join(filter(None, (str(args.build.resolve()), env.get("LD_LIBRARY_PATH"))))
    identity = " ".join(f"{f.name}={digest(f)}" for f in (bench, args.build / "libvera.so.0", SCENE))
    print(stem, flush=True)
    with log.open("w") as stream:
        print("sha256", identity, file=stream)
        print(shlex.join(cmd), file=stream, flush=True)
        run = subprocess.run(cmd, env=env, stdout=stream, stderr=subprocess.STDOUT)
    text = log.read_text()
    if run.returncode:
        raise RuntimeError(f"{log}\n{text[-1500:]}")
    with raw.open(newline="") as stream:
        result = summarize(args, text, list(csv.DictReader(stream)))
    write_summary(args.out / "summary.csv", result)
    print("{device}  {wall_fps} FPS  completion median/p99 {completion_median_ms:.3f}/{completion_p99_ms:.3f} ms"
          "  GPU {gpu_median_ms:.3f}/{gpu_p99_ms:.3f} ms  within 60 FPS {completion_within_60_pct:.2f}%".format(**result))
    print("Median stages (ms)  " + "  ".join(f"{k[:-3]} {result['median_'+k]:.3f}" for k in STAGES))
    print("Mean rates  " + "  ".join(f"{k} {result['mean_'+k]:.4f}" for k in EFFECTS))


if __name__ == "__main__":
    main()
