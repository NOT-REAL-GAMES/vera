#!/usr/bin/env python3
"""Build isolated Slang variants and audit offscreen native Bistro runs from the repo root."""
import argparse
import csv
import hashlib
import math
import os
from pathlib import Path
import statistics
import subprocess
import time

STREET = "--eye 14.6121 4.29315 -41.8093 --target 11.4306 3.5987 -32.3543"
POSES = {"corner": "--eye -12 3.7 5 --target -2.2 3.5 -1.3", "street": STREET,
         "canopy": "--eye 64 4.5 44 --target 73 7 38",
         "travel": STREET + " --dolly -2.5 -1 13 --step 0.008333333333333333"}
ROOT = Path("build/optim")
SCENE = Path("build/bistro/exterior.vera")
RIG = Path("results/night/bistro.lights")
SETTINGS = "pipeline=deferred scale=100 temporal=4 jitter=1 rt_override=restir-fast full_rate_gi=fast lights=427 restir_di=1 di_reference=0 ser=compute"
ARGS = "--resident --daylight --deferred --compact --width 3440 --height 1440 --scale 100 --temporal 4 --jitter --rt 15 --fixed --restir-di --restir-fast"
def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()

# Each shader variant uses one binary across all position and cap choices.
CLUSTERS = {f"clas{cap}{suffix}": {"VERA_CLUSTER_CAP": str(cap), "VERA_CLUSTER_GRID": str(grid)}
            for cap in (32, 64, 128, 256) for grid, suffix in enumerate(("f", "q"))}


CLUSTERS.update({name.replace("clas", prefix): flags
                 for name, flags in CLUSTERS.items() for prefix in ("local", "micro", "mixed", "fast")})


AUTOMATIC = {"auto", "autobase", "autocompact"}


def configure_trial(env, name):
    env.update(CLUSTERS.get(name, {}))
    if name in AUTOMATIC:
        env["VERA_TRACE_PROFILE"] = "1"
        if name == "auto":
            env.pop("VERA_COMPACT_NIGHT_BLAS", None)
        else:
            env["VERA_COMPACT_NIGHT_BLAS"] = "1" if name == "autocompact" else "0"


def variant_path(name):
    if name in AUTOMATIC:
        return ROOT / "auto"
    if name in CLUSTERS:
        if name.startswith("fast"):
            return ROOT / "clasfast"
        if name.startswith("mixed"):
            return ROOT / "clasmix"
        if name.startswith("micro"):
            return ROOT / "clasomm"
        return ROOT / ("claslocal" if name.startswith("local") else "clas")
    return ROOT / name


def build(variant, jobs):
    directory = variant_path(variant)
    flags = "control" if variant == "base" else variant.replace("+", ",")
    extra = []
    if variant in AUTOMATIC:
        flags = ""
        extra.append("-DVERA_AUTO_4080=ON")
    if {"hitorder", "hitlayout"}.intersection(variant.split("+")) and os.getenv("VERA_MESHOPT_SOURCE"):
        extra.append("-DVERA_MESHOPT_SOURCE=" + os.environ["VERA_MESHOPT_SOURCE"])
    if variant in CLUSTERS:
        flags = "shuffle,alpha,clas"
        if not variant.startswith("clas"):
            flags += ",claslocal"
        if variant.startswith(("micro", "mixed", "fast")):
            flags += ",omm"
        if variant.startswith(("mixed", "fast")):
            flags += ",clasmix"
        if variant.startswith("fast"):
            flags += ",clasfast"
        if os.getenv("VERA_MESHOPT_SOURCE"):
            extra.append("-DVERA_MESHOPT_SOURCE=" + os.environ["VERA_MESHOPT_SOURCE"])
    subprocess.run(["cmake", "-S", ".", "-B", directory, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                    "-DVERA_VIEWER=OFF", "-DVERA_EXPERIMENTS=" + flags, *extra], check=True)
    subprocess.run(["cmake", "--build", directory, "--target", "vera-bench", "-j", str(jobs)], check=True)

def summarize(stem):
    log = stem.with_suffix(".log").read_text().splitlines()
    header = next(line for line in log if " 3440x1440 " in line)
    if not set(SETTINGS.split()) <= set(header.split()):
        raise ValueError(f"{stem}: wrong path")
    config = dict(t.split("=", 1) for t in header.split() if "=" in t)
    with stem.with_suffix(".csv").open() as stream:
        rows = list(csv.DictReader(stream))
    if len(rows) != int(config["frames"]):
        raise ValueError(f"{stem}: partial run")
    for i, row in enumerate(rows):
        if not (row["work"] == "world" and int(row["frame"]) == i and row["mask"] == "15"
                and all(float(row[k]) == 1 for k in ("shadow", "reflection", "ao", "gi"))
                and row["missing"] == row["upload_failures"] == "0" and row["revision"] == "1"
                and int(row["as_bytes"]) > 0 and int(row["bytes_read"]) == 1152313416
                and 0 < float(row["interval_ms"]) < math.inf and 0 < float(row["gpu_ms"]) < math.inf):
            raise ValueError(f"{stem}: invalid frame {i}")
    intervals = sorted(float(r["interval_ms"]) for r in rows)
    n = len(rows)
    view, variant, pair, order = stem.name.split("-")
    if variant in CLUSTERS:
        trial = CLUSTERS[variant]
        marker = f"Vera CLAS cap={trial['VERA_CLUSTER_CAP']} grid={trial['VERA_CLUSTER_GRID']} "
        masked = variant.startswith(("mixed", "fast"))
        triangles = 287194 if masked else 2832120
        if masked and "Vera mixed KHR opaque=2544926 CLAS masked=287194" not in log:
            raise ValueError(f"{stem}: wrong mixed-geometry layout")
        if not any(line.startswith(marker) and f"triangles={triangles} " in line
                   and line.endswith("map=11328480" if variant.startswith("clas") else "map=0") for line in log):
            raise ValueError(f"{stem}: missing cluster configuration")
    suffixes = set(variant.split("+"))
    if variant in AUTOMATIC:
        if "Vera night profile: shuffle + meshlet hits" not in log:
            raise ValueError(f"{stem}: automatic profile not active")
        suffixes.update(("hitorder", "omm"))
        if variant == "autocompact":
            suffixes.add("hitcompact")
        elif variant == "autobase" and any(line.startswith("Vera compact KHR ") for line in log):
            raise ValueError(f"{stem}: unwanted compaction")
    if "hitcompact" in suffixes and not any(line.startswith("Vera compact KHR ") for line in log):
        raise ValueError(f"{stem}: missing KHR compaction")
    if "hitsplit" in suffixes and "Vera split KHR opaque=2544926 masked=287194" not in log:
        raise ValueError(f"{stem}: missing split KHR geometry")
    if "hitbase" in suffixes and "Vera KHR direct candidates cutouts=287194" not in log:
        raise ValueError(f"{stem}: missing candidate shortcut")
    if suffixes.intersection({"hitorder", "hitlayout"}) and not any(
            "Vera KHR meshlet hit order cap=64 " in line and line.endswith("cutouts=287194") for line in log):
        raise ValueError(f"{stem}: wrong meshlet hit order")
    if ((variant in CLUSTERS and variant.startswith(("micro", "mixed", "fast")))
            or ("omm" in suffixes and suffixes.intersection({"hitorder", "hitbase", "hitlayout"}))):
        if not any("Vera OMM level=5 triangles=287194 " in line for line in log):
            raise ValueError(f"{stem}: missing opacity micromaps")
    summary = dict(view=view, variant=variant, pair=pair, order=order, warmup=config["warmup"], frames=n,
                   fps=round(1000 / statistics.mean(intervals), 3), p99=intervals[math.ceil(.99*n)-1],
                   hit_5ms=sum(x <= 5 for x in intervals), vram=rows[-1]["vram"], as_bytes=rows[-1]["as_bytes"])
    for key in ("gpu_ms", "lighting_ms", "visibility_ms", "reconstruction_ms", "cpu_ms"):
        summary[key] = round(statistics.median(float(r[key]) for r in rows), 6)
    return summary

def run(args, view, variant, pair, order):
    stem = args.out / f"{view}-{variant}-{pair}-{order}"
    directory = variant_path(variant).resolve()
    exe, lib = directory / "vera-bench", directory / "libvera.so.0"
    env = dict(os.environ, LC_ALL="C", LD_LIBRARY_PATH=str(directory)+os.pathsep+os.getenv("LD_LIBRARY_PATH",""))
    configure_trial(env, variant)
    command = [exe, "--scene", SCENE, "--lights", RIG, *ARGS.split(), "--warmup", str(args.warmup),
               "--frames", str(args.frames), *POSES[view].split(), "--csv", stem.with_suffix(".csv")]
    if args.image:
        command += ["--image", stem.with_suffix(".ppm")]
    with stem.with_suffix(".log").open("w") as stream:
        print(f"unix_start={time.time()} camera={POSES[view]} lib={digest(lib)} bench={digest(exe)} lights={digest(RIG)}", file=stream, flush=True)
        subprocess.run(command, env=env, stdout=stream, stderr=subprocess.STDOUT, check=True)
    if args.image:
        ppm = stem.with_suffix(".ppm")
        subprocess.run(["ffmpeg", "-loglevel", "error", "-nostdin", "-y", "-i", ppm, stem.with_suffix(".png")], check=True)
        ppm.unlink()
    # Historical auto logs predate default compaction. Enforce it on new
    # Bistro captures while keeping the original raw measurements auditable.
    if variant == "auto" and "Vera compact KHR " not in stem.with_suffix(".log").read_text():
        raise ValueError(f"{stem}: automatic BLAS compaction did not run")
    print(summarize(stem), flush=True)

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("variants", nargs="*", help="control or experiment names joined by +")
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--views", nargs="+", choices=list(POSES), default=list(POSES))
    p.add_argument("--pairs", type=int, default=3, help="paired comparisons with alternating order (0 for screening)")
    p.add_argument("--warmup", type=int, default=240)
    p.add_argument("--frames", type=int, default=1000)
    p.add_argument("--build", action="store_true")
    p.add_argument("--build-only", action="store_true")
    p.add_argument("--audit", action="store_true")
    p.add_argument("--image", action="store_true")
    p.add_argument("-j", type=int, default=8)
    args = p.parse_args()
    args.out.mkdir(exist_ok=True, parents=True)
    if not args.audit:
        if not args.variants or not all(v.replace("+","").isalnum() for v in args.variants):
            p.error("supply trial names")
        if args.build or args.build_only:
            for variant in args.variants:
                build(variant, args.j)
        if args.build_only:
            return
        for i in range(max(1, args.pairs)):
            order = -1 if i%2 else 1
            for view in args.views[::order]:
                for variant in args.variants[::order]:
                    run(args, view, variant, i, i%2)
    summaries = [summarize(p.with_suffix("")) for p in sorted(args.out.glob("*-*-*-*.csv"))]
    if summaries:
        with (args.out / "summary.csv").open("w") as stream:
            writer = csv.DictWriter(stream, fieldnames=summaries[0])
            writer.writeheader()
            writer.writerows(summaries)
if __name__ == "__main__":
    main()
