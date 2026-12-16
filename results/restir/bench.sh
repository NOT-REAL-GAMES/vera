#!/usr/bin/env bash
# Native fixed-rate Bistro runs. Give an ordered subset of views for short probes.
set -euo pipefail
cd "$(dirname "$0")/../.."
audit=()
order=("shared restir" "restir shared")
if [[ ${1:-} == --fast ]]; then
    shift
    audit=(--fast)
    order=("shared restir fast" "restir fast shared" "fast shared restir")
    export BISTRO_RESULTS=${BISTRO_RESULTS:-build/restir/fast}
    export BISTRO_PPM_DIR=${BISTRO_PPM_DIR:-build/restir/fast-ppm}
else
    export BISTRO_RESULTS=${BISTRO_RESULTS:-build/restir/results}
    export BISTRO_PPM_DIR=${BISTRO_PPM_DIR:-build/restir/ppm}
fi
export BISTRO_FRAMES=${BISTRO_FRAMES:-1000}
export BISTRO_WARMUP=${BISTRO_WARMUP:-240}
if (( $# == 0 )); then set -- corner street canopy travel; fi
i=0
for view in "$@"; do
    BISTRO_MODES="${order[i % ${#order[@]}]}" tools/bistro_bench.sh "$view"
    i=$((i + 1))
done
python3 results/restir/compare.py "${audit[@]}" "$BISTRO_RESULTS" "$@" > "$BISTRO_RESULTS/comparison.csv.tmp"
mv "$BISTRO_RESULTS/comparison.csv.tmp" "$BISTRO_RESULTS/comparison.csv"
cat "$BISTRO_RESULTS/comparison.csv"
for view in "$@"; do
    if [[ $view == corner ]]; then
        inputs=()
        filters='' tiles=''
        read -r -a modes <<< "${order[0]}"
        for i in "${!modes[@]}"; do
            inputs+=(-i "$BISTRO_RESULTS/corner-${modes[i]}.png")
            filters+="[$i:v]crop=480:240:362:515[p$i];"
            tiles+="[p$i]"
        done
        ffmpeg -nostdin -y -v error "${inputs[@]}" -filter_complex \
            "${filters}${tiles}hstack=inputs=${#modes[@]}[out]" -map '[out]' -frames:v 1 "$BISTRO_RESULTS/awning.png"
    fi
done
