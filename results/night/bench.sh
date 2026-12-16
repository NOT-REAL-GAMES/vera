#!/usr/bin/env bash
# Paired full-rate Bistro captures. Run all views, a list of names, or e.g.
# bash results/night/bench.sh custom --eye -12 3.7 5 --target -2.2 3.5 -1.3
set -euo pipefail
cd "$(dirname "$0")/../.."
export LC_ALL=C
out=${BISTRO_RESULTS:-build/night/results}
bench=${BISTRO_BENCH:-build/vera-bench}
lights=${BISTRO_LIGHTS:-build/bistro/night.lights}
scene=build/bistro/exterior.vera
lib=$(cd "$(dirname "$bench")" && pwd)
export LD_LIBRARY_PATH="$lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
common=(--scene "$scene" --resident --daylight --lights "$lights" --deferred --compact
        --width 3440 --height 1440 --scale 100 --temporal 4 --jitter --rt 15 --fixed
        --warmup "${BISTRO_WARMUP:-240}" --frames "${BISTRO_FRAMES:-1000}")
views=("$@")
if (( $# == 0 )); then
    views=(corner street canopy travel)
elif [[ $1 == custom ]]; then
    if [[ ($# != 9 && $# != 13) || $2 != --eye || $6 != --target || ($# == 13 && ${10} != --dolly) ]]; then
        echo 'Expected custom --eye X Y Z --target X Y Z [--dolly X Y Z]' >&2
        exit 2
    fi
    views=(custom)
    custom=("${@:2}")
else
    for view in "${views[@]}"; do
        case "$view" in
            corner|street|canopy|travel) ;;
            *) echo "Unknown Bistro view $view" >&2; exit 2;;
        esac
    done
fi

mkdir -p "$out"
tmp=$(mktemp -d "$out/.runs.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
if [[ -n ${BISTRO_PPM_DIR:-} ]]; then mkdir -p "$BISTRO_PPM_DIR"; fi
scene_hash=$(sha256sum < "$scene")
modes=(base di)
labels=("ReSTIR DI off" "ReSTIR DI on")
if [[ ${BISTRO_COMPARE_GI:-0} == 1 ]]; then
    modes=(di fast)
    labels=("ReSTIR DI" "ReSTIR DI + Fast GI")
fi
order=("${modes[@]}")
for view in "${views[@]}"; do
    case "$view" in
        corner) pose=(--eye -12 3.7 5 --target -2.2 3.5 -1.3);;
        street|travel) pose=(--eye 14.6121 4.29315 -41.8093 --target 11.4306 3.5987 -32.3543)
            if [[ $view == travel ]]; then pose+=(--dolly -2.5 -1 13); fi;;
        canopy) pose=(--eye 64 4.5 44 --target 73 7 38);;
        custom) pose=("${custom[@]}");;
    esac
    if (( ${#pose[@]} > 8 )); then pose+=(--step 0.008333333333333333); fi
    for mode in "${order[@]}"; do
        extra=()
        if [[ $mode != base ]]; then extra+=(--restir-di); fi
        if [[ $mode == fast ]]; then extra+=(--restir-fast); fi
        stem=$view-$mode
        echo "Measuring $stem"
        rig_hash=$(sha256sum < "$lights")
        rig_count=$(awk 'NF && $1 !~ /^#/ {n++} END {print n+0}' "$lights")
        lib_hash=$(sha256sum < "$lib/libvera.so.0")
        binary_hash=$(sha256sum < "$bench")
        "$bench" "${common[@]}" "${pose[@]}" "${extra[@]}" \
            --csv "$tmp/$stem.csv" --image "$tmp/$stem.ppm" | tee "$tmp/$stem.log"
        {
            echo "camera=${pose[*]}"
            echo "lights_sha256=${rig_hash%% *} scene_sha256=${scene_hash%% *} rig_count=$rig_count"
            echo "libvera_sha256=${lib_hash%% *} bench_sha256=${binary_hash%% *}"
        } >> "$tmp/$stem.log"
        ffmpeg -nostdin -v error -y -i "$tmp/$stem.ppm" -frames:v 1 "$tmp/$stem.png"
        for ext in log csv png; do mv "$tmp/$stem.$ext" "$out/"; done
        if [[ -n ${BISTRO_PPM_DIR:-} ]]; then
            mv "$tmp/$stem.ppm" "$BISTRO_PPM_DIR/"
        else
            rm "$tmp/$stem.ppm"
        fi
    done
    order=("${order[1]}" "${order[0]}")
done

python3 results/night/compare.py "$out" "${views[@]}" > "$tmp/comparison.csv"
mv "$tmp/comparison.csv" "$out/"
cat "$out/comparison.csv"
title="font=DejaVu Sans:fontsize=21:fontcolor=white:y=15"
for view in "${views[@]}"; do
    ffmpeg -nostdin -v error -y -i "$out/$view-${modes[0]}.png" -i "$out/$view-${modes[1]}.png" \
        -filter_complex "[0:v][1:v]hstack,scale=2064:432:flags=lanczos,pad=iw:ih+52:0:52:0x151822,drawtext=$title:x=20:text='${labels[0]}',drawtext=$title:x=1052:text='${labels[1]}'" \
        -frames:v 1 "$out/$view-pair.png"
done
