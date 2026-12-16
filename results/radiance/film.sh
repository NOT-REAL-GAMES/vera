#!/usr/bin/env bash
# Run at the Vera repository root. The original clip is the archived pre-change capture.
set -euo pipefail
tmp=build/radiance
mkdir -p "$tmp"
before=${1:-build/bistro/raster.mp4}
test -f "$before" || { echo 'Pass the original raster capture as argument 1.' >&2; exit 1; }
g++ -std=c++23 -O3 -Iinclude results/radiance/film.cpp -Lbuild -lvera -lvulkan -Wl,-rpath,"$PWD/build" -o "$tmp/film"
for mode in raster adaptive rt; do
    echo "Recording $mode"
    "$tmp/film" "$mode" | ffmpeg -nostdin -y -loglevel error -f rawvideo -pix_fmt rgba -s 3440x1440 -framerate 30 -i - -vf 'scale=1720:720:flags=lanczos:out_color_matrix=bt709,format=yuv420p' -colorspace bt709 -color_primaries bt709 -color_trc bt709 -c:v libx264 -threads 10 -crf 12 -preset veryfast "$tmp/$mode.mp4"
done
style='font=DejaVu Sans:fontsize=23:fontcolor=white:box=1:boxcolor=black@0.72:boxborderw=9:x=26:y=25'
filter="scale=1290:540:flags=lanczos,drawtext=$style:text="
ffmpeg -nostdin -y -loglevel error -i "$before" -i "$tmp/raster.mp4" -i "$tmp/adaptive.mp4" -i "$tmp/rt.mp4" \
    -filter_complex "[0:v]${filter}'Original raster'[a];[1:v]${filter}'Updated raster'[b];[2:v]${filter}'Updated adaptive RT'[c];[3:v]${filter}'Updated full-rate RT'[d];[a][b][c][d]xstack=inputs=4:layout=0_0|w0_0|0_h0|w0_h0:shortest=1[out]" \
    -map '[out]' -c:v libx264 -pix_fmt yuv420p -threads 12 -preset fast -crf 16 -movflags +faststart \
    -metadata title='Vera · Bistro · Daylight comparison' \
    -metadata comment='Amazon Lumberyard Bistro (2017), ORCA, CC BY 4.0. Converted and rendered in Vera with custom daylight. https://developer.nvidia.com/orca/amazon-lumberyard-bistro' results/radiance/lighting.mp4
