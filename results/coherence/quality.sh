#!/usr/bin/env bash
# Requires a current Vera build and the resident Bistro pack. No images are saved.
set -euo pipefail
cd "$(dirname "$0")/../.."
bin=${BIN:-build}
mkdir -p build/coherence
"${CXX:-c++}" -std=c++23 -O3 -Iinclude results/coherence/quality.cpp -L"$bin" -lvera -lvulkan -o build/coherence/quality
LD_LIBRARY_PATH="$bin${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" build/coherence/quality
