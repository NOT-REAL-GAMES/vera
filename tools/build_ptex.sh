#!/usr/bin/env bash
# Optional Linux dependency of the USD importer. Playback never links Ptex.
set -euo pipefail
tools=$(cd "$(dirname "$0")" && pwd)
deps="$tools/../.deps"
commit=42787491dbea182e339074d305b782b14f1ca2be
src="$deps/ptex-src"
build="$deps/ptex-build"
prefix="$deps/ptex"
if [[ ! -d "$src" ]]; then
    git clone --depth=1 --branch v2.5.4 https://github.com/wdas/ptex.git "$src"
fi
if [[ $(git -C "$src" rev-parse HEAD) != "$commit" ]]; then
    echo "Expected Ptex v2.5.4 in $src" >&2
    exit 1
fi
cmake -S "$src" -B "$build" -DCMAKE_BUILD_TYPE=Release -DPTEX_BUILD_DOCS=OFF \
    -DPTEX_BUILD_SHARED_LIBS=OFF -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_PREFIX="$prefix"
cmake --build "$build" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-4}" --target install
"${CXX:-c++}" -std=c++17 -O3 -shared -fPIC -I"$prefix/include" "$tools/ptex_atlas.cpp" \
    "$prefix/lib/libPtex.a" -ldeflate -pthread -o "$prefix/lib/vera_ptex.so.tmp"
mv "$prefix/lib/vera_ptex.so.tmp" "$prefix/lib/vera_ptex.so"
