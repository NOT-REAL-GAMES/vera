#!/usr/bin/env bash
# Alternate which path goes first. Time GPU completion independently of screenshots.
set -euo pipefail
cd "$(dirname "$0")/../.."
export BISTRO_RESULTS=${BISTRO_RESULTS:-build/coherence/results}
export BISTRO_INDEPENDENT_AO=1
BISTRO_MODES="reference rt" tools/bistro_bench.sh corner
BISTRO_MODES="rt reference" tools/bistro_bench.sh street
BISTRO_MODES="reference rt" tools/bistro_bench.sh canopy
BISTRO_MODES="rt reference" tools/bistro_bench.sh travel
