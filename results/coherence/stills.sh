#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
style='font=DejaVu Sans:fontsize=21:fontcolor=white:box=1:boxcolor=black@0.70:boxborderw=8:x=24:y=22'
for view in corner street canopy travel; do
    ffmpeg -v error -nostdin -y -i "$view-reference.png" -i "$view-rt.png" -filter_complex \
        "[0:v]scale=1032:432:flags=lanczos,drawtext=$style:text='Previous full RT'[a];[1:v]scale=1032:432:flags=lanczos,drawtext=$style:text='Coherent full RT'[b];[a][b]hstack[out]" \
        -map '[out]' -frames:v 1 "$view-pair.png"
done
ffmpeg -v error -nostdin -y -i corner-reference.png -i corner-rt.png -filter_complex \
    "[0:v]crop=800:480:1060:895,drawtext=$style:text='Previous full RT'[a];[1:v]crop=800:480:1060:895,drawtext=$style:text='Coherent full RT'[b];[a][b]hstack[out]" \
    -map '[out]' -frames:v 1 corner-detail.png
