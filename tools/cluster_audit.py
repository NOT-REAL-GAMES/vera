#!/usr/bin/env python3
"""Compare exact source triangle IDs from Vera's KHR and CLAS audit shaders.

Run at the project root with build/optim/{audit,clasaudit} already built.
The PPM files contain integer IDs, not colors. No tone mapping, reconstruction,
jitter or lossy image conversion may intervene between the shader and this tool.
"""
import argparse
import csv
import os
from pathlib import Path
import subprocess
import tempfile

import numpy as np

from night_trials import ARGS, POSES, RIG, ROOT, SCENE, SETTINGS, digest

WIDTH, HEIGHT = 3440, 1440
SKY = 0xFFFFFF
TRIANGLES = 2_832_120  # Resident Bistro exterior
AUDIT_ARGS = ARGS.replace("--temporal 4 --jitter", "--temporal 0").split()
EXPECTED = set(SETTINGS.replace("temporal=4 jitter=1", "temporal=0 jitter=0").split())


def decode(path):
    with path.open("rb") as stream:
        if [stream.readline() for _ in range(3)] != [b"P6\n", b"3440 1440\n", b"255\n"]:
            raise ValueError(f"Unexpected PPM format in {path}")
        rgb = np.fromfile(stream, dtype=np.uint8).reshape(HEIGHT, WIDTH, 3)
    codes = rgb[:, :, 0].astype(np.uint32)
    codes |= rgb[:, :, 1].astype(np.uint32) << 8
    codes |= rgb[:, :, 2].astype(np.uint32) << 16
    if np.any((codes > TRIANGLES) & (codes != SKY)) or not np.any((codes != 0) & (codes != SKY)):
        raise ValueError(f"{path} contains invalid source IDs. Check VERA_CLUSTER_AUDIT and source mapping")
    return codes


def capture(args, scratch, view, cap=None, grid=None):
    variant = "audit" if cap is None else args.cluster_build
    tag = "khr" if cap is None else f"clas-{cap}-{grid}"
    stem = args.out / "audit" / f"{view}-{tag}"
    ppm = (stem.parent if args.keep_ids else scratch) / f"{stem.name}.ppm"
    directory = (ROOT / variant).resolve()
    exe = directory / "vera-bench"
    env = dict(os.environ, LC_ALL="C", LD_LIBRARY_PATH=str(directory) + os.pathsep + os.getenv("LD_LIBRARY_PATH", ""))
    for key in ("VERA_CLUSTER_CAP", "VERA_CLUSTER_GRID"):
        env.pop(key, None)
    if cap is not None:
        env.update(VERA_CLUSTER_CAP=str(cap), VERA_CLUSTER_GRID=str(grid))
    command = [exe, "--scene", SCENE, "--lights", RIG, *AUDIT_ARGS,
               "--warmup", str(args.warmup), "--frames", str(args.frames),
               *POSES[view].split(), "--csv", stem.with_suffix(".csv"), "--image", ppm]
    if args.validate:
        command.append("--validate")
    print(f"Capturing {view} {tag}", flush=True)
    with stem.with_suffix(".log").open("w") as log:
        print(f"cap={cap} grid={grid} camera={POSES[view]} lib={digest(directory / 'libvera.so.0')} "
              f"bench={digest(exe)} lights={digest(RIG)}", file=log, flush=True)
        subprocess.run(command, env=env, stdout=log, stderr=subprocess.STDOUT, check=True)
    config = next(line for line in stem.with_suffix(".log").read_text().splitlines() if " 3440x1440 " in line)
    expected = EXPECTED | {f"warmup={args.warmup}", f"frames={args.frames}"}
    if not expected <= set(config.split()):
        raise ValueError(f"{stem} unexpected lighting configuration")
    with stem.with_suffix(".csv").open() as stream:
        rows = list(csv.DictReader(stream))
    if len(rows) != args.frames or any(
        row["work"] != "world" or row["mask"] != "15" or row["revision"] != "1"
        or row["missing"] != "0" or row["upload_failures"] != "0" or int(row["as_bytes"]) <= 0
        or int(row["bytes_read"]) != 1_152_313_416 or float(row["reconstruction_ms"]) != 0
        or not all(float(row[key]) == 1 for key in ("shadow", "reflection", "ao", "gi"))
        for row in rows
    ):
        raise ValueError(f"{stem} incomplete or inconsistent audit run")
    return decode(ppm)


def compare(view, cap, grid, reference, trial, parity):
    # The coherent kernel traces one ray per non-sky pixel. Count primary
    # coverage changes separately from errors on shared secondary rays.
    for bit, name in enumerate(("reflection", "gi")):
        mask = parity == bit
        khr, clas = reference[mask], trial[mask]
        a, b = khr == SKY, clas == SKY
        valid = ~(a | b)
        x, y = khr[valid], clas[valid]
        count = np.count_nonzero
        changed = x != y
        lost = count(changed & (y == 0))
        extra = count(changed & (x == 0))
        wrong = count(changed & (x != 0) & (y != 0))
        mismatch = lost + extra + wrong
        sky_change = count(a != b)
        if mismatch + sky_change != count(khr != clas):
            raise AssertionError("Mismatch categories are incomplete")
        yield dict(view=view, cap=cap, grid=grid, ray=name, pixels=khr.size,
                   sky_khr=count(a), sky_clas=count(b), sky_mismatch=sky_change, common_rays=x.size,
                   hits_khr=count((khr != 0) & ~a), hits_clas=count((clas != 0) & ~b),
                   same_hit=count((~changed) & (x != 0)), same_miss=count((~changed) & (x == 0)),
                   lost_hit=lost, extra_hit=extra, different_hit=wrong, ray_mismatch=mismatch,
                   ray_mismatch_pct=100 * mismatch / x.size if x.size else 0,
                   pixel_mismatch=mismatch + sky_change)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--out", type=Path, default=Path("results/night/cluster"))
    p.add_argument("--warmup", type=int, default=32)
    p.add_argument("--frames", type=int, default=1, help="vera-bench saves one additional untimed frame after these")
    p.add_argument("--cluster-build", default="clasaudit", choices=("clasaudit", "claslocalaudit", "clasommaudit", "clasmixaudit"))
    p.add_argument("--caps", nargs="+", type=int, choices=(32, 64, 128, 256), default=[128, 256])
    p.add_argument("--grid", nargs="+", type=int, choices=(0, 1), default=[0, 1])
    p.add_argument("--views", nargs="+", choices=("corner", "street", "canopy"), default=["corner", "street", "canopy"])
    p.add_argument("--keep-ids", action="store_true", help="retain all source-ID PPM images under audit/")
    p.add_argument("--validate", action="store_true")
    args = p.parse_args()
    if args.frames < 1 or args.warmup < 1:
        p.error("warmup and frames must be positive")
    (args.out / "audit").mkdir(parents=True, exist_ok=True)
    parity = (np.arange(HEIGHT, dtype=np.uint16)[:, None] ^ np.arange(WIDTH, dtype=np.uint16)) & 1
    rows = []
    with tempfile.TemporaryDirectory(dir=args.out) as tmp:
        scratch = Path(tmp)
        for view in args.views:
            reference = capture(args, scratch, view)
            for cap in args.caps:
                for grid in args.grid:
                    trial = capture(args, scratch, view, cap, grid)
                    for row in compare(view, cap, grid, reference, trial, parity):
                        rows.append(row)
                        print(f"  {row['ray']}: {row['ray_mismatch']}/{row['common_rays']} changed, "
                              f"{row['sky_mismatch']} primary coverage changes", flush=True)
        report = scratch / "audit.csv"
        with report.open("w", newline="") as stream:
            writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
            writer.writeheader()
            writer.writerows(rows)
        report.replace(args.out / report.name)


if __name__ == "__main__":
    main()
