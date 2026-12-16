#!/usr/bin/env bash
# Rebuild the earlier Fast ReSTIR kernel in an isolated source copy.
set -euo pipefail
cd "$(dirname "$0")/../.."
src=build/visibility/strict-source
bin=build/visibility/strict
mkdir -p "$src"
cp -r CMakeLists.txt cmake include src tools shaders "$src/"
patch --batch --forward -d "$src" -p0 < results/visibility/previous.patch
cmake -S "$src" -B "$bin" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DVERA_VIEWER=OFF
cmake --build "$bin" --target vera-bench -j8
