#!/usr/bin/env bash
# Native, same-frame comparison. Crop coordinates are in the 3440 x 1440 captures.
set -euo pipefail
cd "$(dirname "$0")/../.."
out=${BISTRO_RESULTS:-build/night/results}
ffmpeg -nostdin -v error -y -i "$out/corner-di.png" -vf scale=1720:720:flags=lanczos -frames:v 1 "$out/cafe.png"
for view in street corner canopy; do
    case $view in
        street) position=982:182;;
        corner) position=342:494;;
        canopy) position=1328:288;;
    esac
    crop="crop=512:448:$position"
    style="font=DejaVu Sans:fontsize=22:fontcolor=white:y=16"
    ffmpeg -nostdin -v error -y -i "$out/quality/$view-base-settled.png" \
        -i "$out/quality/$view-di-settled.png" -i "$out/quality/$view-reference-settled.png" \
        -filter_complex "[0:v]$crop[a];[1:v]$crop[b];[2:v]$crop[c];[a][b][c]hstack=inputs=3,pad=iw:ih+54:0:54:0x151822,drawtext=$style:x=20:text='ReSTIR DI off',drawtext=$style:x=532:text='ReSTIR DI on',drawtext=$style:x=1044:text='All local lights'" \
        -frames:v 1 "$out/quality/$view-detail.png"
done
