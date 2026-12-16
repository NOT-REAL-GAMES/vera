#!/usr/bin/env bash
# Exercise the real daylight scene without using validation timings for performance.
set -eo pipefail
cd "$(dirname "$0")/.."
source tools/validation-env.sh
export VERA_TEST_VALIDATE=1 VK_LAYER_VALIDATE_SYNC=1
export PATH="$PWD/.deps/xvfb/usr/bin:$PATH"
ctest --test-dir build --output-on-failure
for mode in raster adaptive rt; do
    echo "Viewer $mode"
    SDL_VIDEO_DRIVER=x11 xvfb-run -a -s '-screen 0 1280x720x24' tools/bistro_view.sh "$mode" corner \
        --width 1032 --height 432 --frames 32 --validate
done

common=(--scene build/bistro/exterior.vera --resident --daylight --deferred --compact
        --eye -12 3.7 5 --target -2.2 3.5 -1.3 --temporal 4 --jitter --warmup 8 --validate)
for rt in 0 15; do
    build/vera-bench "${common[@]}" --width 1032 --height 432 --dolly 1 0 0 --rt "$rt" --frames 24
done
# Odd dimensions exercise partial blocks and depth reconstruction at the viewport edge.
check() {
    echo "Options $*"
    build/vera-bench "${common[@]}" --width 1031 --height 431 --frames 12 "$@"
}
check --rt 15 --fixed --all-effects
check --rt 15 --fixed --temporal 0
check --rt 15 --fixed --reference-rt
check --rt 15 --vram-mib 1200 --fixed
check --prepass --rt 0
check --forward --rt 0
