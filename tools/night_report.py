#!/usr/bin/env python3
"""Summarize native trials. Retain every measured completion interval, including stalls."""
import argparse
import csv
import math
from collections import defaultdict
from pathlib import Path
import statistics
from night_trials import summarize


def aggregate(directory, reference="control"):
    groups = defaultdict(list)
    for path in sorted(directory.glob("*-*-*-*.csv")):
        meta = summarize(path.with_suffix(""))
        with path.open() as stream:
            frames = list(csv.DictReader(stream))
        groups[meta["view"], meta["variant"]].append((meta, frames))
    if not groups:
        raise ValueError(f"No raw captures in {directory}")
    results = []
    for (view, variant), trials in groups.items():
        rows = [row for _,frames in trials for row in frames]
        intervals = sorted(float(r["interval_ms"]) for r in rows)
        pairs = {(s["pair"],s["order"]):s["fps"] for s,_ in trials}
        controls = {(s["pair"],s["order"]):s["fps"] for s,_ in groups.get((view,reference),[])}
        paired = [100*(pairs[p]/controls[p]-1) for p in pairs if p in controls]
        s = dict(view=view,variant=variant,runs=len(trials),frames=len(rows),
                 fps=round(1000/statistics.mean(intervals),3),p99_ms=intervals[math.ceil(.99*len(rows))-1],
                 le_5ms_pct=round(100*sum(t<=5 for t in intervals)/len(rows),4),
                 wins=sum(t>0 for t in paired),pairs=len(paired),
                 mean_paired_pct=round(statistics.mean(paired),3) if paired else "")
        for k in ["gpu_ms","lighting_ms","visibility_ms","reconstruction_ms","cpu_ms","vram","as_bytes"]:
            s[k] = round(statistics.median(float(row[k]) for row in rows),6)
        results.append(s)
    with (directory / "pooled.csv").open("w") as f:
        writer = csv.DictWriter(f,fieldnames=results[0])
        writer.writeheader()
        writer.writerows(results)
    for r in results:
        print(f"{r['view']:7} {r['variant']:28} {r['fps']:7.2f} FPS  {r['p99_ms']:6.3f} ms P99  "
              f"{r['lighting_ms']:6.3f} ms lighting  {r['visibility_ms']:5.3f} ms visibility  "
              f"{r['mean_paired_pct']}% vs {reference}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directories", nargs="+", type=Path)
    parser.add_argument("--reference", default="control", help="experiment used as the paired baseline")
    args = parser.parse_args()
    for directory in args.directories:
        aggregate(directory, args.reference)
