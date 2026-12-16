#!/usr/bin/env bash
# Render the same 420 poses as the previous full-rate capture, separately from timed runs.
set -euo pipefail
cd "$(dirname "$0")/../.."
here=results/coherence
tmp=build/coherence/shared
mkdir -p "$tmp"
prior=${1:-build/coherence/rt.mp4}
test -f "$prior" || { echo 'Pass the independent AO recording as argument 1.' >&2; exit 1; }
g++ -std=c++23 -O3 -Iinclude results/radiance/film.cpp -Lbuild -lvera -lvulkan -Wl,-rpath,"$PWD/build" -o "$tmp/film"
"$tmp/film" shared | ffmpeg -nostdin -y -loglevel error -f rawvideo -pix_fmt rgba -s 3440x1440 -framerate 30 -i - \
    -vf 'scale=1720:720:flags=lanczos:out_color_matrix=bt709,format=yuv420p' -colorspace bt709 \
    -color_primaries bt709 -color_trc bt709 -c:v libx264 -threads 10 -crf 12 -preset veryfast "$tmp/rt.mp4"
style='font=DejaVu Sans:fontsize=24:fontcolor=white:box=1:boxcolor=black@0.72:boxborderw=9:x=28:y=25'
ffmpeg -nostdin -y -loglevel error -i "$prior" -i "$tmp/rt.mp4" \
    -filter_complex "[0:v]drawtext=$style:text='Independent AO and GI'[a];[1:v]drawtext=$style:text='Shared AO and GI ray'[b];[a][b]vstack=inputs=2[out]" \
    -map '[out]' -c:v libx264 -pix_fmt yuv420p -threads 12 -preset fast -crf 15 -movflags +faststart \
    -metadata title='Vera · Bistro · AO and GI query reuse' \
    -metadata comment='Amazon Lumberyard Bistro (2017), ORCA, CC BY 4.0. Converted and rendered in Vera with custom daylight. https://developer.nvidia.com/orca/amazon-lumberyard-bistro' "$here/shared-ao-gi.mp4"
