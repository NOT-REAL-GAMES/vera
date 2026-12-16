#!/usr/bin/env python3
"""Rebuild the Bistro CLAS summary from the raw trial and ray audit CSV files."""
import argparse
import csv
import math
from pathlib import Path
import statistics

from night_trials import CLUSTERS, POSES, summarize
from night_report import aggregate

BASE = "shuffle+alpha"
PROFILE = "shuffle+omm+alpha"
VARIANTS = [BASE, "clas128f", "clas128q", "clas256f", "clas256q", PROFILE]


def read(path):
    with path.open() as stream:
        return list(csv.DictReader(stream))


def write(path, rows):
    with path.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)


def ray_audit(root):
    counts = read(root / "audit.csv")
    results = []
    for variant in VARIANTS[:-1]:
        key = CLUSTERS.get(variant)
        suffix = f"clas-{key['VERA_CLUSTER_CAP']}-{key['VERA_CLUSTER_GRID']}" if key else "khr"
        for view in ("corner", "street", "canopy"):
            samples = read(root / "audit" / f"{view}-{suffix}.csv")
            ms = [float(row["lighting_ms"]) for row in samples]
            if not all(0 < x < math.inf for x in ms):
                raise ValueError(f"invalid timestamps for {view} {variant}")
            row = dict(variant=variant, view=view, frames=len(ms), audit_ms=statistics.median(ms))
            if key:
                rays = [r for r in counts if r["view"] == view and r["cap"] == key["VERA_CLUSTER_CAP"]
                        and r["grid"] == key["VERA_CLUSTER_GRID"]]
                if len(rays) != 2 or {r["ray"] for r in rays} != {"reflection", "gi"}:
                    raise ValueError(f"missing audit data for {view} {variant}")
                for col in ("common_rays", "sky_mismatch", "lost_hit", "extra_hit", "different_hit", "ray_mismatch"):
                    row[col] = sum(int(r[col]) for r in rays)
                row["changed_pct"] = 100 * row["ray_mismatch"] / row["common_rays"]
                if row["sky_mismatch"] or row["ray_mismatch"] != row["lost_hit"] + row["extra_hit"] + row["different_hit"]:
                    raise ValueError(f"inconsistent coverage for {view} {variant}")
            results.append(row)
    write(root / "ray-summary.csv", sorted(results, key=lambda r: r["variant"]))


def full_frames(root, group, variants, reference):
    paired = root / group
    aggregate(paired, reference)
    timings = {}
    for name in variants:
        paths = sorted(paired.glob(f"*-{name}-*-*.csv"))
        runs = [summarize(path.with_suffix("")) for path in paths]
        if name == PROFILE or name.endswith("+omm"):
            if not all("Vera OMM level=5 triangles=287194 " in path.with_suffix(".log").read_text() for path in paths):
                raise ValueError(f"missing micromaps in {name}")
        keys = {(r["view"], r["pair"], r["order"], r["warmup"], r["frames"]) for r in runs}
        if name == reference:
            expected = keys
        if len(keys) != len(paths) or keys != expected or {r["view"] for r in runs} != set(POSES):
            raise ValueError(f"unmatched captures for {name}")
        if len({r["frames"] for r in runs}) != 1 or len({sum(r["view"] == v for r in runs) for v in POSES}) != 1:
            raise ValueError("need equal sample counts per view")
        rows = [r for path in paths for r in read(path)]
        intervals = sorted(float(row["interval_ms"]) for row in rows)
        frames = len(intervals)
        timings[name] = dict(variant=name, frames=frames, fps=1000 / statistics.mean(intervals),
                             p99_ms=intervals[math.ceil(.99 * frames) - 1],
                             le5_pct=100 * sum(ms <= 5 for ms in intervals) / frames,
                             mean_ms=statistics.mean(intervals),
                             mean_lighting_ms=statistics.mean(float(r["lighting_ms"]) for r in rows),
                             as_mib=statistics.median(int(r["as_bytes"]) for r in rows) / 2**20)
    for row in timings.values():
        for name, key in ((BASE, "delta_khr_pct"), (PROFILE, "delta_profile_pct")):
            if name in timings:
                row[key] = 100 * (row["fps"] / timings[name]["fps"] - 1)
    write((root if group == "paired" else paired) / "overview.csv", list(timings.values()))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", nargs="?", type=Path, default=Path("results/night/cluster"))
    parser.add_argument("--audit-only", action="store_true")
    args = parser.parse_args()
    ray_audit(args.root)
    if not args.audit_only:
        full_frames(args.root, "paired", VARIANTS, BASE)
        for group in ("small", "mixed", "order", "controls"):
            path = args.root / group / "summary.csv"
            if path.exists():
                names = sorted({r["variant"] for r in read(path)} - {PROFILE})
                if not names or not all(n in CLUSTERS or n in ("shuffle+alpha+hitorder+omm", "shuffle+alpha+hitbase+omm", "shuffle+alpha+hitlayout+omm") for n in names):
                    raise ValueError(f"unexpected variants in {path}")
                full_frames(args.root, group, [PROFILE, *names], PROFILE)
