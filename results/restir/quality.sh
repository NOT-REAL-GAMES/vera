#!/usr/bin/env bash
# Requires a current Vera build and build/bistro/exterior.vera. No image files are written.
set -euo pipefail
cd "$(dirname "$0")/../.."
bin=${BIN:-build}
mkdir -p build/restir
"${CXX:-c++}" -std=c++23 -O3 -Iinclude results/restir/quality.cpp -L"$bin" -lvera -lvulkan -o build/restir/quality
LD_LIBRARY_PATH="$bin${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" build/restir/quality
