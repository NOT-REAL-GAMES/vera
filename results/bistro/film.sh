#!/usr/bin/env bash
# Launch at the Vera repository root. No timing is taken during readback or encoding.
set -euo pipefail
g++ -std=c++23 -O3 -Iinclude results/bistro/film.cpp -Lbuild -lvera -lvulkan -Wl,-rpath,"$PWD/build" -o build/bistro/film
for mode in raster rt; do
    build/bistro/film "$mode" | ffmpeg -nostdin -y -loglevel error -f rawvideo -pix_fmt rgba -s 3440x1440 -framerate 30 -i - -vf 'scale=1720:720:flags=lanczos:out_color_matrix=bt709,format=yuv420p' -colorspace bt709 -color_primaries bt709 -color_trc bt709 -c:v libx264 -threads 10 -crf 12 -preset veryfast build/bistro/"$mode".mp4
done
style='font=DejaVu Sans:fontsize=23:fontcolor=white:box=1:boxcolor=black@0.69:boxborderw=10:x=32:y=30'
ffmpeg -nostdin -y -loglevel error -i build/bistro/raster.mp4 -i build/bistro/rt.mp4 \
    -filter_complex "[0:v]drawtext=$style:text='Raster'[a];[1:v]drawtext=$style:text='Ray tracing   /   all four effects at full rate'[b];[a][b]vstack=inputs=2[out]" \
    -map '[out]' -c:v libx264 -threads 12 -preset fast -crf 16 -movflags +faststart \
    -metadata title='Vera · Amazon Lumberyard Bistro · Raster and ray tracing' \
    -metadata comment='Amazon Lumberyard Bistro (2017), ORCA, CC BY 4.0. Converted and rendered in Vera with custom daylight. https://developer.nvidia.com/orca/amazon-lumberyard-bistro' results/bistro/vera-bistro.mp4
