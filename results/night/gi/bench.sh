#!/usr/bin/env bash
# Same poses, device and DI estimator. Only the indirect estimator changes.
set -euo pipefail
cd "$(dirname "$0")/../../.."
export BISTRO_COMPARE_GI=1
export BISTRO_RESULTS=${BISTRO_RESULTS:-build/night/gi/results}
exec bash results/night/bench.sh "$@"
