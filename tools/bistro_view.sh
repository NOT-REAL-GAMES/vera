#!/usr/bin/env bash
# Launch the exterior from a benchmark pose, using the shared night rig for either night mode.
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-adaptive}
view=${2:-corner}
case "$mode" in
    raster) effects=();;
    rt) effects=(--rt 15);;
    adaptive) effects=(--rt 15 --budget 8.333333);;
    night|night-di)
        rig=${BISTRO_LIGHTS:-build/bistro/night.lights}
        if [[ ! -f $rig ]]; then
            python=${PYTHON:-.deps/assets-venv/bin/python}
            if [[ ! -x $python ]]; then python=python3; fi
            "$python" tools/bistro_lights.py build/bistro/exterior.npz "$rig"
        fi
        effects=(--rt 15 --lights "$rig")
        if [[ $mode == night-di ]]; then effects+=(--restir-di); fi;;
    *) echo 'Use raster, rt, adaptive, night or night-di' >&2; exit 2;;
esac
case "$view" in
    corner) pose=(--eye -12 3.7 5 --target -2.2 3.5 -1.3);;
    street) pose=(--eye 14.6121 4.29315 -41.8093 --target 11.4306 3.5987 -32.3543);;
    canopy) pose=(--eye 64 4.5 44 --target 73 7 38);;
    *) echo 'Use corner, street or canopy' >&2; exit 2;;
esac
exec build/vera-viewer --scene build/bistro/exterior.vera --resident --daylight --deferred --compact \
    --width 3440 --height 1440 --preset native --jitter "${effects[@]}" "${pose[@]}" "${@:3}"
