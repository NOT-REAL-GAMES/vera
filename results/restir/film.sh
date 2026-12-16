#!/usr/bin/env bash
# Untimed replay of 420 camera poses. Capture every fourth frame at 120 simulation steps/s.
set -euo pipefail
cd "$(dirname "$0")/../.."
out=${BISTRO_RESULTS:-build/restir/results}
tmp=build/restir/film
top=shared
bottom=restir
label_a='Shared AO and GI ray'
label_b='Shared ray + ReSTIR GI'
file=restir-gi
if [[ ${1:-} == --fast ]]; then
    out=${BISTRO_RESULTS:-build/restir/fast}
    top=restir
    bottom=fast
    label_a='ReSTIR GI'
    label_b='Fast ReSTIR GI'
    file=fast-gi
fi
mkdir -p "$out" "$tmp"
"${CXX:-c++}" -std=c++23 -O3 -Iinclude results/radiance/film.cpp -Lbuild -lvera -lvulkan \
    -Wl,-rpath,"$PWD/build" -o "$tmp/film"
for mode in "$top" "$bottom"; do
    "$tmp/film" "$mode" | ffmpeg -nostdin -y -loglevel error -f rawvideo -pix_fmt rgba \
        -s 3440x1440 -framerate 30 -i - \
        -vf 'scale=1720:720:flags=lanczos:out_color_matrix=bt709,format=yuv420p' \
        -colorspace bt709 -color_primaries bt709 -color_trc bt709 \
        -c:v libx264 -threads 10 -crf 12 -preset veryfast "$tmp/$mode.mp4"
    frames=$(ffprobe -v error -select_streams v:0 -show_entries stream=nb_frames -of csv=p=0 "$tmp/$mode.mp4")
    [[ "$frames" == 420 ]] || { echo "$mode capture has $frames frames, expected 420" >&2; exit 1; }
done
style='font=DejaVu Sans:fontsize=24:fontcolor=white:box=1:boxcolor=black@0.72:boxborderw=9:x=28:y=25'
ffmpeg -nostdin -y -loglevel error -i "$tmp/$top.mp4" -i "$tmp/$bottom.mp4" \
    -filter_complex "[0:v]drawtext=$style:text='$label_a'[a];[1:v]drawtext=$style:text='$label_b'[b];[a][b]vstack=inputs=2[out]" \
    -map '[out]' -c:v libx264 -pix_fmt yuv420p -threads 12 -preset fast -crf 15 -movflags +faststart \
    -colorspace bt709 -color_primaries bt709 -color_trc bt709 \
    -metadata title="Vera · Bistro · $label_a and $label_b" \
    -metadata comment='Amazon Lumberyard Bistro (2017), ORCA, CC BY 4.0. Converted and rendered in Vera with custom daylight. https://developer.nvidia.com/orca/amazon-lumberyard-bistro https://creativecommons.org/licenses/by/4.0/' \
    "$out/$file.mp4"
