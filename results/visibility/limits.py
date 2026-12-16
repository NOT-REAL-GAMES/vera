"""Compare the same Fast ReSTIR build with visibility tolerances of 0 and 12."""
import csv
from pathlib import Path
import re
import statistics
import sys

root = Path(sys.argv[1] if len(sys.argv) > 1 else "build/visibility/results/limits")
out = csv.writer(sys.stdout, lineterminator="\n")
out.writerow(("view", "limit", "fps_a", "fps_b", "mean_fps", "lighting_ms_a", "lighting_ms_b", "mean_lighting_ms"))
for view in ("corner", "street", "canopy", "travel"):
    for limit in (0, 12):
        fps, lighting = [], []
        for run in ("a", "b"):
            base = root / f"{limit}-{run}" / f"{view}-fast"
            log = base.with_suffix(".log").read_text()
            if not {"3440x1440", "frames=600", "warmup=120", "scale=100", "jitter=1",
                    "full_rate_gi=fast"}.issubset(log.split()):
                raise ValueError(f"Unexpected settings in {base}")
            with base.with_suffix(".csv").open() as file:
                rows = list(csv.DictReader(file))
            if len(rows) != 600 or any(row["missing"] != "0" or row["upload_failures"] != "0"
                                      or row["mask"] != "15" or any(float(row[r]) != 1 for r in
                                      ("shadow", "reflection", "ao", "gi")) for row in rows):
                raise ValueError(f"Unexpected workload in {base}")
            fps.append(float(re.search(r" fps=([.\d]+)", log)[1]))
            lighting.append(statistics.median(float(row["lighting_ms"]) for row in rows))
        out.writerow([view, limit, *fps, round(statistics.mean(fps), 2),
                      *(round(x, 4) for x in lighting), round(statistics.mean(lighting), 4)])
