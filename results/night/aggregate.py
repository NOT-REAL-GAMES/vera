"""Report mean throughput and combined completion interval percentiles over both run orders."""
import csv
import math
import os
from pathlib import Path
import statistics
import subprocess
import sys

root = Path(sys.argv[1] if len(sys.argv) > 1 else "build/night/results")
views = ("corner", "street", "canopy", "travel")
runs = []
identity = {}
for folder, order in [(root, views), (root / "reverse", views[::-1])]:
    audit = subprocess.check_output([sys.executable, "results/night/compare.py", folder, *order])
    if audit != (folder / "comparison.csv").read_bytes():
        raise ValueError("Comparison table differs from measured frames")
    run = {}
    for row in csv.DictReader(audit.decode().splitlines()):
        key = row["view"], row["mode"]
        path = folder / "-".join(key)
        lines = path.with_suffix(".log").read_text().splitlines()
        config = (lines[0], *lines[2:])
        if identity.setdefault(key, config) != config:
            raise ValueError(f"Different camera, build or settings for {key}")
        with path.with_suffix(".csv").open() as f:
            intervals = [float(r["interval_ms"]) for r in csv.DictReader(f)]
        run[key] = (float(row["fps"]), intervals)
    runs.append(run)
out = csv.writer(sys.stdout, lineterminator="\n")
out.writerow(["view","mode","fps_first","fps_reverse","mean_fps","p99_ms","pct_le_5ms","pct_le_8.333ms","frames"])
for view in views:
    for mode in (("di", "fast") if os.getenv("BISTRO_COMPARE_GI") == "1" else ("base", "di")):
        data = [run[view,mode] for run in runs]
        fps = [f for f,_ in data]
        times = sorted(t for _,values in data for t in values)
        n = len(times)
        out.writerow([view,mode,*fps,round(statistics.mean(fps),2),times[math.ceil(.99*n)-1],
                      100*sum(t <= 5 for t in times)/n,100*sum(t <= 1000/120 for t in times)/n,n])
