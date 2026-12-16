#!/usr/bin/env bash
# Replay the original shared-ray experiment using the current default renderer.
set -euo pipefail
cd "$(dirname "$0")/../.."
dst=build/coherence/shared
export BISTRO_RESULTS="$dst/data" BISTRO_PPM_DIR="$dst" BISTRO_MODES=rt BISTRO_INDEPENDENT_AO=0
tools/bistro_bench.sh corner
bash results/coherence/quality.sh | tee "$dst/data/quality.log"
tools/bistro_bench.sh street canopy travel
