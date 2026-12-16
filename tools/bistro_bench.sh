#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C
dir=${BISTRO_RESULTS:-build/bistro/results}
ppm=${BISTRO_PPM_DIR:-build/bistro}
mkdir -p "$dir" "$ppm"
# Each invocation has its own renderer so the raster baseline never builds a BLAS.
measure(){
  local view="$1" variant="$2" extra=() rt=0
  shift 2
  case "$variant" in
    raster) ;;
    rt) rt=15; extra+=(--fixed)
        if [[ ${BISTRO_INDEPENDENT_AO:-0} == 1 ]]; then extra+=(--independent-ao); fi;;
    shared) rt=15; extra+=(--fixed);;
    restir) rt=15; extra+=(--fixed --restir-gi);;
    fast) rt=15; extra+=(--fixed --restir-fast);;
    reference) rt=15; extra+=(--fixed --reference-rt);;
    adaptive) rt=15;;
    *) exit 2;;
  esac
  local f="$dir/$view-$variant"
  "${BISTRO_BENCH:-build/vera-bench}" --scene build/bistro/exterior.vera --resident --daylight --deferred --compact \
      --width 3440 --height 1440 --scale 100 --temporal 4 --jitter --warmup "${BISTRO_WARMUP:-240}" \
      --frames "${BISTRO_FRAMES:-1000}" --rt "$rt" "${extra[@]}" "$@" --image "$f.ppm" --csv "$f.csv" | tee "$f.log"
  ffmpeg -loglevel error -nostdin -y -i "$f.ppm" -frames:v 1 "$f.png"
  if [[ ! "$dir" -ef "$ppm" ]]; then mv "$f.ppm" "$ppm/$view-$variant.ppm"; fi
}
# Optional ordered subset for paired full-rate comparisons.
read -r -a modes <<<"${BISTRO_MODES:-raster rt adaptive}"
if [[ $# == 0 ]]; then set -- corner street canopy travel; fi
for v in "$@"; do
  case "$v" in
    corner) pose=(--eye -12 3.7 5 --target -2.2 3.5 -1.3);;
    street) pose=(--eye 14.6121 4.29315 -41.8093 --target 11.4306 3.5987 -32.3543);;
    canopy) pose=(--eye 64 4.5 44 --target 73 7 38);;
    travel) pose=(--eye 14.6121 4.29315 -41.8093 --target 11.4306 3.5987 -32.3543 --dolly -2.5 -1 13 --step 0.008333333333333333);;
    *) echo "Unknown Bistro view $v" >&2; exit 2;;
  esac
  for m in "${modes[@]}"; do
    echo "$v $m"
    measure "$v" "$m" "${pose[@]}"
  done
done
