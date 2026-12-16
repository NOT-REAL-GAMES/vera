#!/usr/bin/env python3
"""Run Vera's five-environment route and report each ten-second segment.

The default matrix gates native raster and RT on all three existing packs.
Use --generate to build missing packs (over 322 GiB for all three).
Use --dry-run to inspect the matrix without creating files or starting Vulkan.
Only a full native run can pass or fail qualification. Other configurations
report comparisons. Each run starts a new renderer, leaving OS caches intact.
"""
import argparse
import csv
import itertools
import math
from pathlib import Path
import shlex
import struct
import subprocess
import sys

# Raw texture payload in GiB, system and device asset budgets in MiB.
PROFILES = {"small": (2, 8192, 4096), "large": (64, 32768, 10240), "massive": (256, 32768, 10240)}
NATIVE = "3440x1440"
RESOLUTIONS = ("1920x1080", "2560x1440", NATIVE, "3840x2160")


def parse():
    cli = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    cli.add_argument("--bench", type=Path, default=Path("build/vera-bench"))
    cli.add_argument("--asset-dir", type=Path, default=Path("build"))
    cli.add_argument("--out", type=Path, default=Path("results/qualification"))
    cli.add_argument("--profiles", "--profile", nargs="+", choices=PROFILES, default=list(PROFILES))
    cli.add_argument("--generate", action="store_true", help="generate missing packs with tools/assets.py")
    cli.add_argument("--workers", type=int, default=1, choices=range(1, 13), help="asset generator workers")
    cli.add_argument("--gpu", type=int, default=0)
    cli.add_argument("--district", type=int, default=0, help="zero-based 50-second lap")
    cli.add_argument("--modes", nargs="+", choices=("raster", "rt"), default=["raster", "rt"])
    cli.add_argument("--pipeline", choices=("default", "forward", "prepass", "deferred"), default="default")
    cli.add_argument("--compact", action="store_true")
    cli.add_argument("--repeat", type=int, default=1)
    cli.add_argument("--warmup", type=int, default=300)
    cli.add_argument("--frames", type=int, help="short comparison, sample the entire lap in a multiple of 5")
    resolutions = cli.add_mutually_exclusive_group()
    resolutions.add_argument("--resolutions", nargs="+", choices=RESOLUTIONS, default=[NATIVE])
    resolutions.add_argument("--multi-resolution", action="store_true", help="all four output sizes")
    cli.add_argument("--scales", nargs="+", type=int, choices=(100, 75, 50, 25), default=[100])
    cli.add_argument("--temporal", type=int, choices=(1, 2, 3), default=2, help="reduced-resolution preset")
    cli.add_argument("--native-filter", action="store_true", help="use temporal mode 4 at 100 percent")
    cli.add_argument("--sampling", choices=("fixed", "jittered", "both"), default="fixed")
    cli.add_argument("--dry-run", action="store_true")
    args = cli.parse_args()
    if args.gpu < 0 or args.warmup < 1 or args.repeat < 1:
        cli.error("GPU index must be nonnegative and warmup and repeat counts must be positive")
    if args.frames is not None and (args.frames < 5 or args.frames % 5):
        cli.error("--frames must be a positive multiple of five")
    if any(not 0 <= args.district < PROFILES[name][0] // 2 for name in args.profiles):
        cli.error("district index exceeds one of the selected packs")
    if args.multi_resolution:
        args.resolutions = RESOLUTIONS
    return args


def prepare(args, profile):
    pack = args.asset_dir / f"{profile}.vera"
    alternate = args.asset_dir / f"profile-{profile}.vera"
    if not pack.exists() and alternate.exists():
        pack = alternate
    if args.generate and not pack.exists():
        command = [sys.executable, str(Path(__file__).with_name("assets.py")), "route", str(pack),
                   "--profile", profile, "--workers", str(args.workers)]
        print(shlex.join(command), flush=True)
        if not args.dry_run:
            subprocess.run(command, check=True)
    if not args.dry_run:
        if not pack.is_file():
            raise ValueError(f"Missing {pack}. Use --generate or set --asset-dir")
        with pack.open("rb") as source:
            header = source.read(16)
        gib = PROFILES[profile][0]
        if header != struct.pack("<8sII", b"VERAAS01", 81 * (gib // 2), 2) or pack.stat().st_size < gib << 30:
            raise ValueError(f"{pack} does not match the {profile} profile")
    return pack


def summarize(path, frames, gate, name, writer):
    with path.open(newline="") as source:
        rows = list(csv.DictReader(source))
    if len(rows) != frames:
        raise ValueError(f"{path} contains {len(rows)} of {frames} expected frames")
    passed = True
    summary = []
    for env in [*range(5), "all"]:
        group = rows if env == "all" else [r for r in rows if int(r["environment"]) == env]
        if len(group) != (frames if env == "all" else frames // 5):
            raise ValueError(f"{path} has incomplete environment {env}")
        intervals = sorted(float(r["interval_ms"]) for r in group)
        n = len(group)
        misses = sum(int(r["miss"]) for r in group)
        passed &= misses * 100 <= n
        summary.append([name, env, n, misses, intervals[math.ceil(.99 * n) - 1],
                        intervals[math.ceil(.999 * n) - 1], intervals[-1],
                        max(int(r["missing"]) for r in group), max(int(r["upload_failures"]) for r in group),
                        ("PASS" if misses * 100 <= n else "FAIL") if gate else "comparison"])
    for row in summary:
        writer.writerow([*row, ("PASS" if passed else "FAIL") if gate else "comparison"])
    return passed


def run(args, packs, writer):
    sampling = ["fixed", "jittered"] if args.sampling == "both" else [args.sampling]
    failed = False
    cases = itertools.product(packs, args.modes, args.resolutions, args.scales, sampling,
                              range(1, args.repeat + 1))
    for profile, mode, resolution, scale, sample, run_id in cases:
        _, ram, vram = PROFILES[profile]
        mask = 15 if mode == "rt" else 0
        frames = args.frames or (6000 if mask else 12000)
        gate = resolution == NATIVE and scale == 100 and args.frames is None
        jitter = sample == "jittered"
        temporal = args.temporal if scale < 100 else (4 if args.native_filter or jitter else 0)
        width, height = resolution.split("x")
        pipeline = args.pipeline + ("-compact" if args.compact else "")
        name = (f"{profile}-d{args.district}-gpu{args.gpu}-{mode}-{pipeline}-{resolution}-{scale}-"
                f"t{temporal}-{sample}-n{frames}-r{run_id}")
        if not gate:
            name += "-comparison"
        output = args.out / f"{name}.csv"
        cmd = [str(args.bench), "--scene", str(packs[profile]), "--gpu", str(args.gpu),
               "--ram-mib", str(ram), "--vram-mib", str(vram), "--rt", str(mask),
               "--width", width, "--height", height, "--time", str(50 * args.district),
               "--frames", str(frames), "--warmup", str(args.warmup), "--scale", str(scale),
               "--temporal", str(temporal), "--csv", str(output)]
        if gate:
            cmd.append("--gate")
        if args.frames:
            cmd.extend(["--step", str(50 / frames)])
        if jitter:
            cmd.append("--jitter")
        if args.pipeline != "default":
            cmd.append("--" + args.pipeline)
        if args.compact:
            cmd.append("--compact")
        print(shlex.join(cmd), flush=True)
        if args.dry_run:
            continue
        result = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        print(result.stdout, end="", flush=True)
        (args.out / f"{name}.log").write_text(shlex.join(cmd) + "\n" + result.stdout, encoding="utf-8")
        if result.returncode and not (gate and result.returncode == 2):
            raise ValueError(f"benchmark error in {name} (exit {result.returncode})")
        passed = summarize(output, frames, gate, name, writer)
        if gate:
            if passed != (result.returncode == 0):
                raise ValueError(f"CSV and benchmark disagree on {name}")
            failed |= not passed
    return 2 if failed else 0


def main():
    args = parse()
    packs = {p: prepare(args, p) for p in args.profiles}
    if args.dry_run:
        return run(args, packs, None)
    args.out.mkdir(exist_ok=True, parents=True)
    with (args.out / "summary.csv").open("w", newline="", buffering=1) as out:
        writer = csv.writer(out)
        writer.writerow(["case", "environment", "frames", "misses", "p99_ms", "p99.9_ms", "max_ms",
                         "peak_missing", "upload_failures", "interval_result", "case_result"])
        return run(args, packs, writer)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        print(f"qualify: {exc}", file=sys.stderr)
        sys.exit(1)
