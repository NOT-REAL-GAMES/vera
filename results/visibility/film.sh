#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
out=${BISTRO_RESULTS:-build/visibility/results}
mkdir -p "$out" build/visibility
"${CXX:-c++}" -std=c++23 -O3 -Iinclude results/visibility/film.cpp -Lbuild -lvera -lvulkan \
    -Wl,-rpath,"$PWD/build" -o build/visibility/film
style="font=DejaVu Sans:fontsize=18:fontcolor=white"
echo 'mode,awning_temporal_rms_rgb8' >"$out/awning.csv"
build/visibility/film 2>>"$out/awning.csv" | ffmpeg -nostdin -v error -y -f rawvideo -pix_fmt rgba \
    -s 960x560 -framerate 30 -i - \
    -vf "drawtext=$style:x=16:y=11:text='Shared AO and GI',drawtext=$style:x=496:y=11:text='Optimized Fast ReSTIR GI',drawtext=$style:x=16:y=291:text='Frame-to-frame change ×8',drawtext=$style:x=752:y=291:text='Quarter speed',scale=out_color_matrix=bt709,format=yuv420p" \
    -colorspace bt709 -color_primaries bt709 -color_trc bt709 -c:v libx264 -threads 8 -crf 11 \
    -preset fast -movflags +faststart -metadata title='Bistro · Shared and Fast ReSTIR GI' \
    -metadata comment='Amazon Lumberyard Bistro (2017), ORCA, CC BY 4.0. Converted exterior rendered in Vera with custom daylight. https://developer.nvidia.com/orca/amazon-lumberyard-bistro https://creativecommons.org/licenses/by/4.0/' \
    "$out/awning.mp4"
