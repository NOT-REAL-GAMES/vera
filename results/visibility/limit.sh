#!/usr/bin/env bash
# Isolate skipping low-impact queries from the remaining shader changes.
set -euo pipefail
cd "$(dirname "$0")/../.."
out=${BISTRO_RESULTS:-build/visibility/results}/limits
bin=build/visibility/fullcheck
cmake -S . -B "$bin" -GNinja -DCMAKE_BUILD_TYPE=Release -DVERA_VIEWER=OFF -DVERA_GI_VISIBILITY_LIMIT=0
cmake --build "$bin" --target vera-bench -j8
grep -qx 'VERA_GI_VISIBILITY_LIMIT:STRING=12' build/CMakeCache.txt
export BISTRO_MODES=fast BISTRO_FRAMES=600 BISTRO_WARMUP=120
for view in corner street canopy travel; do
    for run in 0-a 12-a 12-b 0-b; do
        binary=build/vera-bench
        if [[ $run == 0-* ]]; then binary=$bin/vera-bench; fi
        lib=$(cd "$(dirname "$binary")" && pwd)
        LD_LIBRARY_PATH="$lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" BISTRO_BENCH="$binary" \
            BISTRO_RESULTS="$out/$run" BISTRO_PPM_DIR="$out/$run" tools/bistro_bench.sh "$view"
        rm "$out/$run/$view-fast."{ppm,png}
    done
done
python3 results/visibility/limits.py "$out" > "$out/comparison.csv"
