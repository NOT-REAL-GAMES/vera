#!/usr/bin/env bash
# Create labeled contact sheets from the unmodified, matched native frames.
set -euo pipefail
old=results/bistro
new=results/radiance
style='font=DejaVu Sans:fontsize=23:fontcolor=white:box=1:boxcolor=black@0.72:boxborderw=9:x=26:y=25'
filter="scale=1032:432:flags=lanczos,drawtext=$style:text="
for v in corner street canopy travel; do
    ffmpeg -nostdin -y -loglevel error \
        -i "$old/$v-raster.png" -i "$new/$v-raster.png" \
        -i "$old/$v-adaptive.png" -i "$new/$v-adaptive.png" \
        -filter_complex "[0:v]${filter}'Original raster'[a];[1:v]${filter}'Updated raster'[b];[2:v]${filter}'Original adaptive RT'[c];[3:v]${filter}'Updated adaptive RT'[d];[a][b][c][d]xstack=inputs=4:layout=0_0|w0_0|0_h0|w0_h0[out]" \
        -map '[out]' -frames:v 1 "$new/$v-comparison.png"
done
