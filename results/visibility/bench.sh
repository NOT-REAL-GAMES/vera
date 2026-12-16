#!/usr/bin/env bash
# Compare fixed-rate shared AO/GI, the previous Fast ReSTIR and the new Fast ReSTIR.
set -euo pipefail
cd "$(dirname "$0")/../.."
out=${BISTRO_RESULTS:-build/visibility/results}
strict=${VERA_STRICT_BIN:-build/visibility/strict/vera-bench}
current=${BISTRO_BENCH:-build/vera-bench}
export BISTRO_FRAMES=${BISTRO_FRAMES:-1000}
export BISTRO_WARMUP=${BISTRO_WARMUP:-240}
if (( $# == 0 )); then set -- corner street canopy travel; fi

# A copied vera-bench retains its original RUNPATH. Pin the matching Slang shaders
# by putting the library beside each executable first in the dynamic loader search.
for binary in "$strict" "$current"; do
    if [[ ! -x "$binary" || ! -f "$(dirname "$binary")/libvera.so.0" ]]; then
        echo "Expected $binary and its matching libvera.so.0 in the same directory" >&2
        exit 1
    fi
done
if cmp -s "$(dirname "$strict")/libvera.so.0" "$(dirname "$current")/libvera.so.0"; then
    echo 'The strict and current renderer libraries are identical.' >&2
    exit 1
fi

mkdir -p "$out"
tmp=$(mktemp -d "$out/.runs.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
order=("shared strict fast" "strict fast shared" "fast shared strict")
i=0
for view in "$@"; do
    for mode in ${order[i % 3]}; do
        variant=$mode
        binary=$current
        if [[ $mode == strict ]]; then
            variant=fast
            binary=$strict
        fi
        lib=$(cd "$(dirname "$binary")" && pwd)
        hash=$(sha256sum "$lib/libvera.so.0")
        echo "Measuring $view $mode"
        LD_LIBRARY_PATH="$lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" BISTRO_BENCH="$binary" \
            BISTRO_RESULTS="$tmp" BISTRO_PPM_DIR="$tmp" BISTRO_MODES="$variant" tools/bistro_bench.sh "$view"
        printf 'variant=%s libvera_sha256=%s\n' "$mode" "${hash%% *}" >> "$tmp/$view-$variant.log"
        for ext in log csv png; do
            mv "$tmp/$view-$variant.$ext" "$out/$view-$mode.$ext"
        done
        rm "$tmp/$view-$variant.ppm"
    done
    i=$((i + 1))
done

python3 results/visibility/compare.py "$out" "$@" > "$tmp/comparison.csv"
mv "$tmp/comparison.csv" "$out/comparison.csv"
cat "$out/comparison.csv"
for view in "$@"; do
    if [[ $view == corner ]]; then
        crop='crop=480:240:362:515'
        ffmpeg -nostdin -y -v error -i "$out/corner-shared.png" -i "$out/corner-strict.png" \
            -i "$out/corner-fast.png" -filter_complex \
            "[0:v]${crop}[a];[1:v]${crop}[b];[2:v]${crop}[c];[a][b][c]hstack=inputs=3[out]" \
            -map '[out]' -frames:v 1 "$out/awning.png"
    fi
done
