#!/usr/bin/env bash
# Difference at native resolution, computed before scaling or image compression.
set -euo pipefail
cd "$(dirname "$0")/../../.."
out=${BISTRO_RESULTS:-build/night/gi/results}
for view in corner street canopy travel; do
    case "$view" in
        corner) pos=342:494;;
        street) pos=982:182;;
        canopy) pos=1328:288;;
        travel) pos=1250:542;;
    esac
    style='font=DejaVu Sans:fontsize=21:fontcolor=white:y=15'
    crop="crop=512:448:$pos,format=gbrp,split"
    ffmpeg -v error -nostdin -y -i "$out/$view-di.png" -i "$out/$view-fast.png" \
        -filter_complex "[0:v]$crop[a][ac];[1:v]$crop[b][bc];[ac][bc]blend=all_mode=difference,lutrgb=r=val*64:g=val*64:b=val*64[d];[a][b][d]hstack=inputs=3,pad=iw:ih+52:0:52:0x151822,drawtext=$style:x=18:text='ReSTIR DI only',drawtext=$style:x=530:text='DI + Fast ReSTIR GI',drawtext=$style:x=1042:text='Absolute difference  ×64'" \
        -frames:v 1 -pix_fmt rgb24 "$out/$view-detail.png"
done
