#!/usr/bin/env bash
# BISTRO_RESULTS=results/night/gi bash results/night/gi/quality.sh corner street canopy
# BISTRO_CROP=512:448:342:494 bash results/night/gi/quality.sh --film corner
# BISTRO_CROP=768:640:848:216 bash results/night/gi/quality.sh --film travel
#
# Untimed native RGB8. DI stays on in both modes. Signed bias is Fast GI minus
# shared GI. Each threshold counts pixels with any channel above that absolute
# difference. Temporal RMS compares consecutive frames within one mode/window.
# Compare post-cut 0–7 and settled 32–47 against each other by mode, then
# against a separate 64-frame mean from DI only (80–143) for consistency.
# The mean is a noisy proxy and does not represent ground-truth illumination.
# Film records 240 frames after 96 warmup, plays at 1/4 speed and measures the
# unamplified crop. The 64× panel displays the absolute difference per channel.
set -euo pipefail
cd "$(dirname "$0")/../../.."
export LC_ALL=C
out=${BISTRO_RESULTS:-build/night/gi/results}/quality
lights=${BISTRO_LIGHTS:-build/bistro/night.lights}
lib=$(cd "${BIN:-build}" && pwd)
mkdir -p "$out"
tmp=$(mktemp -d "$out/.check.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
"${CXX:-c++}" -std=c++23 -O3 -Iinclude -Itools results/night/gi/quality.cpp -L"$lib" \
    -lvera -lvulkan -o "$tmp/check"
export LD_LIBRARY_PATH="$lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

film=0
if [[ ${1:-} == --film ]]; then film=1; shift; fi
if (( $# == 0 )); then set -- corner; fi
header='view,window,width,height,x,y,lights,frames,mae,rmse,signed_mean,any_gt2_pct,any_gt4_pct,any_gt8_pct,di_temporal_rms,fast_temporal_rms'
echo "$header,di_rmse_vs_di64,fast_rmse_vs_di64" >"$tmp/quality.csv"
for view in "$@"; do
    case "$view" in
        corner) position=342:494;;
        street) position=982:182;;
        canopy) position=1328:288;;
        travel) position=982:182;;
        *) echo "Unknown view $view" >&2; exit 2;;
    esac
    check=("$tmp/check" "$tmp" "$lights" "$view")
    if (( !film )); then
        "${check[@]}"
        for stem in "$tmp/$view-"{di,fast}-{cut,settled}; do
            ffmpeg -nostdin -v error -y -f rawvideo -pix_fmt rgba -s 3440x1440 \
                -i "$stem.rgba" -frames:v 1 -pix_fmt rgb24 "$stem.png"
            rm "$stem.rgba"
        done
        continue
    fi
    crop=${BISTRO_CROP:-512:448:$position}
    if [[ ! $crop =~ ^([1-9][0-9]*):([1-9][0-9]*):([0-9]+):([0-9]+)$ ]]; then
        echo 'Expected BISTRO_CROP=W:H:X:Y' >&2; exit 2
    fi
    IFS=: read -r w h x y <<< "$crop"
    echo "$header" >"$tmp/$view-film.csv"
    style="font=DejaVu Sans:fontsize=21:fontcolor=white:y=15"
    "${check[@]}" "$w" "$h" "$x" "$y" | ffmpeg -nostdin -v error -y \
        -f rawvideo -pix_fmt rgba -s "$((3*w))x${h}" -framerate 30 -i - \
        -vf "pad=ceil(iw/2)*2:ceil(ih/2)*2+52:0:52:0x151822,drawtext=$style:x=18:text='ReSTIR DI only',drawtext=$style:x=$((w+18)):text='ReSTIR DI + Fast GI',drawtext=$style:x=$((2*w+18)):text='Absolute difference  ×64',scale=out_color_matrix=bt709,format=yuv420p" \
        -colorspace bt709 -color_primaries bt709 -color_trc bt709 -c:v libx264 -threads 8 -crf 12 \
        -preset fast -movflags +faststart -metadata title="Vera Bistro · $view · Fast GI at quarter speed" \
        -metadata comment="Amazon Lumberyard Bistro (2017), ORCA, CC BY 4.0. Converted exterior in Vera with custom night lighting. Native 3440x1440, crop $crop. https://developer.nvidia.com/orca/amazon-lumberyard-bistro https://creativecommons.org/licenses/by/4.0/" \
        "$tmp/$view.mp4"
    frames=$(ffprobe -v error -select_streams v:0 -show_entries stream=nb_frames -of csv=p=0 "$tmp/$view.mp4")
    if [[ $frames != 240 ]]; then echo "Expected 240 frames, got $frames" >&2; exit 1; fi
done
if (( film )); then
    cat "$tmp/"*-film.csv
    mv "$tmp/"*.mp4 "$tmp/"*-film.csv "$out/"
else
    cat "$tmp/quality.csv"
    mv "$tmp/"*.png "$tmp/quality.csv" "$out/"
fi
