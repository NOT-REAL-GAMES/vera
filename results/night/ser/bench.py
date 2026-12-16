"""Sweep Bistro SER modes at native 3440 x 1440 with DI and Fast GI.

Run from the repository root. Use a separate --out directory for --reverse.
Each invocation rebuilds summary.csv from all saved pairs in that directory.
Use --audit alone to repeat this without invoking Vulkan or FFmpeg.
"""
import argparse
import csv
import hashlib
import itertools
import math
import os
from pathlib import Path
import re
import statistics
import struct
import subprocess
import tempfile

STREET = "--eye 14.6121 4.29315 -41.8093 --target 11.4306 3.5987 -32.3543"
POSES = {
    "corner": "--eye -12 3.7 5 --target -2.2 3.5 -1.3",
    "street": STREET,
    "canopy": "--eye 64 4.5 44 --target 73 7 38",
    "travel": STREET + " --dolly -2.5 -1 13 --step 0.008333333333333333",
}
MODES = ("compute", "raygen", "direction", "material", "bounce", "validation", "hits", "stratum", "surface")
SCENE = Path("build/bistro/exterior.vera")
RIG = Path("results/night/bistro.lights")
SETTINGS = "pipeline=deferred scale=100 temporal=4 jitter=1 rt_override=restir-fast full_rate_gi=fast " \
           "lights=427 restir_di=1 di_reference=0"


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def measure(args, tmp, view, mode, scene_hash):
    print(f"Measuring {view} {mode}", flush=True)
    stem = tmp / f"{view}-{mode}"
    lib = args.bench.resolve().parent
    env = dict(os.environ, LC_ALL="C", LD_LIBRARY_PATH=str(lib) + os.pathsep + os.getenv("LD_LIBRARY_PATH", ""))
    hashes = f"scene_sha256={scene_hash} lights_sha256={digest(RIG)} " \
             f"bench_sha256={digest(args.bench)} libvera_sha256={digest(lib / 'libvera.so.0')}"
    command = [args.bench, "--scene", SCENE, "--resident", "--daylight", "--lights", RIG,
               "--deferred", "--compact", "--width", "3440", "--height", "1440", "--scale", "100",
               "--temporal", "4", "--jitter", "--rt", "15", "--fixed", "--restir-di", "--restir-fast",
               "--warmup", str(args.warmup), "--frames", str(args.frames), *POSES[view].split()]
    if mode != "compute":
        command += ["--ser", mode]
    with stem.with_suffix(".log").open("w") as log:
        subprocess.run([*command, "--csv", stem.with_suffix(".csv"), "--image", stem.with_suffix(".ppm")],
                       env=env, stdout=log, check=True)
        print(f"camera={POSES[view]}", hashes, sep="\n", file=log)
    subprocess.run(["ffmpeg", "-nostdin", "-loglevel", "error", "-y", "-i", stem.with_suffix(".ppm"),
                    "-frames:v", "1", stem.with_suffix(".png")], check=True)
    stem.with_suffix(".ppm").unlink()
    _, stats = audit(stem)
    if (stats["warmup"], stats["frames"]) != (args.warmup, args.frames):
        raise ValueError(f"{stem}: wrong run length")
    print(f"{stats['fps']} FPS, p99 {stats['p99_ms']:.3f} ms", flush=True)
    for ext in (".csv", ".png", ".log"):
        stem.with_suffix(ext).replace(args.out / (stem.name + ext))


def audit(stem):
    view, mode = stem.name.split("-", 1)
    config, result, camera, hashes = stem.with_suffix(".log").read_text().splitlines()
    device, _, settings = config.partition(" 3440x1440 ")
    options = dict(token.split("=", 1) for token in settings.split())
    if not (" driver=" in device and set(SETTINGS.split()).issubset(settings.split())
            and options.pop("ser", None) == mode and camera == f"camera={POSES[view]}"
            and re.fullmatch(r"scene_sha256=\w{64} lights_sha256=\w{64} bench_sha256=\w{64} libvera_sha256=\w{64}", hashes)
            and result.startswith("world indexed mask=15 run=1 ")):
        raise ValueError(f"{stem}: missing metadata, wrong workload or renderer fallback")
    with stem.with_suffix(".png").open("rb") as f:
        header = f.read(24)
        if header[:8] != b"\x89PNG\r\n\x1a\n" or struct.unpack(">II", header[16:]) != (3440, 1440):
            raise ValueError(f"{stem}: expected native PNG")
    with stem.with_suffix(".csv").open() as f:
        rows = list(csv.DictReader(f))
    n = len(rows)
    if not n or n != int(options["frames"]):
        raise ValueError(f"{stem}: incomplete run")
    vram = int(rows[0]["vram"])
    for i, row in enumerate(rows):
        if not (row["work"] == "world" and row["path"] == "indexed" and row["run"] == "1"
                and int(row["frame"]) == i and row["mask"] == "15"
                and all(float(row[k]) == 1 for k in ("shadow", "reflection", "ao", "gi"))
                and row["missing"] == row["upload_failures"] == "0" and row["revision"] == "1"
                and int(row["bytes_read"]) == 1152313416 and int(row["vram"]) == vram > 0
                and int(row["as_bytes"]) > 0 and 0 < float(row["interval_ms"]) < math.inf
                and 0 < float(row["lighting_ms"]) <= float(row["gpu_ms"]) < math.inf):
            raise ValueError(f"{stem}: bad frame {i}")
    summary = dict(item.split("=", 1) for item in result.split() if "=" in item)
    fps = float(summary["fps"])
    times = sorted(float(r["interval_ms"]) for r in rows)
    p99 = times[math.ceil(n * .99) - 1]
    within = sum(t <= 1000 / 120 for t in times)
    if not (0 < fps < math.inf and abs(p99 - float(summary["p99"])) <= .0001
            and summary["misses"] == f"{n-within}/{n}"):
        raise ValueError(f"{stem}: inconsistent FPS, percentile or misses")
    stats = dict(view=view, mode=mode, fps=fps, p99_ms=p99, frac_le_5ms=sum(t <= 5 for t in times) / n)
    stats["frac_le_8.333ms"] = within / n
    for stage in ("gpu", "lighting"):
        samples = [float(row[stage + "_ms"]) for row in rows]
        if abs(statistics.median_low(samples) - float(summary[stage + "50"])) > .0001:
            raise ValueError(f"{stem}: inconsistent {stage} median")
        stats[stage + "_median_ms"] = round(statistics.median(samples), 6)
    stats.update(vram_bytes=vram, frames=n, warmup=int(options["warmup"]))
    return (device, options, hashes), stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=Path("build/night/ser"))
    parser.add_argument("--bench", type=Path, default=Path("build/vera-bench"))
    parser.add_argument("--views", nargs="+", choices=POSES)
    parser.add_argument("--modes", nargs="+", choices=MODES)
    parser.add_argument("--warmup", type=int, default=240)
    parser.add_argument("--frames", type=int, default=1000)
    parser.add_argument("--reverse", action="store_true")
    parser.add_argument("--audit", action="store_true")
    args = parser.parse_args()
    if args.warmup < 0 or args.frames < 1 or (args.frames < 2 and "travel" in (args.views or POSES)):
        parser.error("need positive frames, at least two for travel, and nonnegative warmup")
    args.out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.out) as directory:
        tmp = Path(directory)
        if not args.audit:
            scene_hash = digest(SCENE)
            pairs = list(itertools.product(args.views or POSES, args.modes or MODES))
            for view, mode in reversed(pairs) if args.reverse else pairs:
                measure(args, tmp, view, mode, scene_hash)
        rows = {}
        identity = None
        for view in POSES:
            for log in sorted(args.out.glob(f"{view}-*.log")):
                config, stats = audit(log.with_suffix(""))
                if identity is not None and identity != config:
                    raise ValueError(f"{log}: mixed configurations, inputs or builds, use a separate --out")
                identity = config
                rows[view, stats["mode"]] = stats
        if not rows:
            parser.error("no captured runs")
        for key in itertools.product(args.views or [], args.modes or []):
            if key not in rows:
                parser.error(f"missing capture {key}")
        with (tmp / "summary.csv").open("w") as f:
            writer = csv.DictWriter(f, fieldnames=next(iter(rows.values())).keys(), lineterminator="\n")
            writer.writeheader()
            writer.writerows(rows[k] for k in itertools.product(POSES, MODES) if k in rows)
        (tmp / "summary.csv").replace(args.out / "summary.csv")


if __name__ == "__main__":
    main()
