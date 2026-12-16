#!/usr/bin/env bash
# Run independently of captures. Same lateral displacement as edges.cpp,
# repeated in both run orders over a longer frame window.
set -euo pipefail
cd "$(dirname "$0")/../../.."
export LC_ALL=C
out=${BISTRO_RESULTS:-build/night/bounce/results}/edge-cost
mkdir -p "$out"
flags=(--scene build/bistro/exterior.vera --resident --daylight --deferred --compact
       --lights "${BISTRO_LIGHTS:-results/night/bistro.lights}" --restir-di --rt 15 --fixed
       --width 3440 --height 1440 --scale 100 --temporal 4 --jitter --step 0.008333333333333333
       --eye -12.24334 3.7 4.62146 --target -2.44334 3.5 -1.67854 --dolly 0.48668 0 0.75708
       --warmup 120 --frames 360)
echo "variant,fps,lighting_median_ms,gpu_median_ms,p99_ms"
for id in original1 rotated1 rotated2 original2; do
    lib=build
    if [[ $id == rotated* ]]; then lib=build/night/bounce/rotated; fi
    LD_LIBRARY_PATH="$PWD/$lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" build/vera-bench "${flags[@]}" \
      --csv "$out/$id.csv" >"$out/$id.log"
    sha256sum "$lib/libvera.so.0" >> "$out/$id.log"
    python3 - "$id" "$out" <<'PY'
import csv
from pathlib import Path
import sys
name, folder = sys.argv[1:]
p = Path(folder) / name
rows = list(csv.DictReader(p.with_suffix(".csv").open()))
config, values, _ = p.with_suffix(".log").read_text().splitlines()
assert {"restir_di=1", "full_rate_gi=shared", "lights=427"}.issubset(config.split())
assert len(rows) == 360 and all(
    r["missing"] == r["upload_failures"] == "0" and
    all(float(r[k]) == 1 for k in ("shadow", "ao", "reflection", "gi")) for r in rows
)
stats = dict(t.split("=",1) for t in values.split() if "=" in t)
print(name, *[stats[k] for k in ("fps","lighting50","gpu50","p99")], sep=",")
PY
done
