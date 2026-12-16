#!/usr/bin/env bash
# Show the change introduced by secondary lamp sampling. ReSTIR DI stays on.
set -euo pipefail
cd "$(dirname "$0")/../../.."
out=${BISTRO_RESULTS:-build/night/bounce/results}
panel="scale=1290:540:flags=lanczos,pad=iw:ih+48:0:48:0x151822,drawtext=font=DejaVu Sans:fontsize=20:fontcolor=white:x=20:y=14"
for view in corner street canopy travel; do
    ffmpeg -v error -nostdin -y -i "results/night/gi/$view-di.png" -i "$out/$view-di.png" \
        -filter_complex "[0:v]format=gbrp,split[a][x];[1:v]format=gbrp,split[b][y];
            [x][y]blend=all_mode=difference,lutrgb=r=val*8:g=val*8:b=val*8[d];
            [a]$panel:text='Earlier build  /  Local lights at primary surfaces'[sa];
            [b]$panel:text='Current build  /  Local lights at primary and diffuse hits'[sb];
            [d]$panel:text='Absolute difference  ×8'[sc];
            [sa][sb][sc]vstack=inputs=3" \
        -frames:v 1 -pix_fmt rgb24 "$out/$view-lighting.png"
done
