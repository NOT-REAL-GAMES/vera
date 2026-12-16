#!/usr/bin/env bash
# BISTRO_RESULTS=results/night bash results/night/quality.sh corner street
# BISTRO_CROP=800:400:200:435 bash results/night/quality.sh --film corner
# Crop syntax is W:H:X:Y. To replay another pose, replace "corner" with
# custom --eye X Y Z --target X Y Z. All captures are untimed.
#
# Quality compares matched RGB8 frames with the exhaustive local-light variant.
# "cut" covers frames 0–7 after an explicit cut and "settled" covers 32–47.
# temporal_rms measures consecutive-frame changes within that window including
# jitter. delta_error_rms subtracts the reference's corresponding change first.
# signed_mean is sample minus reference. any_gt8_pct counts pixels with any
# channel error over eight levels. PNGs preserve frames 0 and 47.
set -euo pipefail
cd "$(dirname "$0")/../.."
export LC_ALL=C
out=${BISTRO_RESULTS:-build/night/results}/quality
lights=${BISTRO_LIGHTS:-build/bistro/night.lights}
width=${BISTRO_WIDTH:-3440}
height=${BISTRO_HEIGHT:-1440}
lib=$(cd "${BIN:-build}" && pwd)
mkdir -p "$out"
tmp=$(mktemp -d "$out/.quality.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
"${CXX:-c++}" -std=c++23 -O3 -Iinclude -Itools results/night/quality.cpp -L"$lib" \
    -lvera -lvulkan -o "$tmp/check"
export LD_LIBRARY_PATH="$lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

film=0
if [[ ${1:-} == --film ]]; then
    film=1
    shift
    crop=${BISTRO_CROP:-800:400:200:435}
    if [[ ! $crop =~ ^([1-9][0-9]*):([1-9][0-9]*):([0-9]+):([0-9]+)$ ]]; then
        echo "Expected BISTRO_CROP=W:H:X:Y" >&2
        exit 2
    fi
    IFS=: read -r w h x y <<< "$crop"
fi
views=("$@")
if (( $# == 0 )); then
    views=(corner)
elif [[ $1 == custom ]]; then
    if [[ $# != 9 || $2 != --eye || $6 != --target ]]; then
        echo 'Expected custom --eye X Y Z --target X Y Z' >&2
        exit 2
    fi
    views=(custom)
    custom=("${@:3:3}" "${@:7:3}")
fi
echo 'view,mode,window,width,height,lights,frames,mae,rmse,temporal_rms,reference_temporal_rms,delta_error_rms,signed_mean,any_gt8_pct' >"$tmp/quality.csv"
for view in "${views[@]}"; do
    case "$view" in
        corner) camera=(-12 3.7 5 -2.2 3.5 -1.3);;
        street) camera=(14.6121 4.29315 -41.8093 11.4306 3.5987 -32.3543);;
        canopy) camera=(64 4.5 44 73 7 38);;
        custom) camera=("${custom[@]}");;
        *) echo "Unknown static Bistro view $view" >&2; exit 2;;
    esac
    check=("$tmp/check" "$tmp" "$lights" "$view" "$width" "$height" "${camera[@]}")
    if (( !film )); then
        "${check[@]}" >>"$tmp/quality.csv"
        for stem in "$tmp/$view-"{base,di,reference}-{cut,settled}; do
            ffmpeg -nostdin -v error -y -f rawvideo -pix_fmt rgba -s "${width}x${height}" \
                -i "$stem.rgba" -frames:v 1 -pix_fmt rgb24 "$stem.png"
            rm "$stem.rgba"
        done
        continue
    fi
    echo 'mode,width,height,x,y,frames,temporal_rms' >"$tmp/$view-film.csv"
    "${check[@]}" base "$w" "$h" "$x" "$y" >"$tmp/base.rgba"
    raw=(-f rawvideo -pix_fmt rgba -s "${w}x$((2*h+88))" -framerate 30)
    title="font=DejaVu Sans:fontsize=21:fontcolor=white:y=12"
    detail="font=DejaVu Sans:fontsize=18:fontcolor=0xC2CBDB:y=$((h+57))"
    "${check[@]}" di "$w" "$h" "$x" "$y" | ffmpeg -nostdin -v error -y \
        "${raw[@]}" -i "$tmp/base.rgba" "${raw[@]}" -i - \
        -filter_complex "[0:v][1:v]hstack,drawtext=$title:x=18:text='ReSTIR DI off',drawtext=$title:x=$((w+18)):text='ReSTIR DI on',drawtext=$detail:x=18:text='Frame-to-frame change  ×8',drawtext=$detail:x=$((w+18)):text='Native crop   ·   Quarter speed',scale=out_color_matrix=bt709,format=yuv420p" \
        -colorspace bt709 -color_primaries bt709 -color_trc bt709 -c:v libx264 -threads 8 -crf 12 \
        -preset fast -movflags +faststart -metadata title="Vera Bistro at night · $view · ReSTIR DI" \
        -metadata comment="Amazon Lumberyard Bistro (2017), ORCA, CC BY 4.0. Converted exterior in Vera with custom night lighting. Native ${width}x${height}, crop $crop. https://developer.nvidia.com/orca/amazon-lumberyard-bistro https://creativecommons.org/licenses/by/4.0/" \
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
