#!/usr/bin/env bash
# Untimed RGB8. Run bash results/night/bounce/edges.sh >results/night/bounce/edges.csv
# Override BASE_BIN and TEST_BIN with library directories, or pass a test
# directory as argument 1. Pass --base-only to capture the original alone.
# DI stays enabled with shared GI. The common reference enumerates primary
# point lights while retaining the same sampled secondary bounce and jitter.
#
# Camera moves 0.9 m right across the scooter and chairs over 48 frames.
# Edges are current reference pixels with a >=12 luma-level boundary to a
# cardinal neighbor. Reveals are a proxy based on a >5% nearer previous depth
# at a jitter-corrected reprojection. Both masks include subpixel changes.
# The residual delta is the RMS temporal change of the signed reference error
# at a fixed pixel, using the current mask. Raw temporal RMS includes motion.
set -euo pipefail
cd "$(dirname "$0")/../../.."
export LC_ALL=C
base=$(realpath -e "${BASE_BIN:-build}/libvera.so.0")
testdir=${1:-${TEST_BIN:-build/night/bounce/rotated}}
lights=${BISTRO_LIGHTS:-build/bistro/night.lights}
testlib=
if [[ $testdir != --base-only && ( $# != 0 || -n ${TEST_BIN:-} || -e $testdir/libvera.so.0 ) ]]; then
    testlib=$(realpath -e "$testdir/libvera.so.0")
    if cmp -s "$base" "$testlib"; then
        echo "Expected two distinct renderer builds" >&2
        exit 2
    fi
else
    echo 'Evaluating the original renderer alone' >&2
fi
mkdir -p build/night/bounce
tmp=$(mktemp -d build/night/bounce/.edges.XXXXXXXX)
trap 'rm -rf "$tmp"' EXIT
"${CXX:-c++}" -std=c++23 -O3 -Iinclude -Itools results/night/bounce/edges.cpp \
    -L"$(dirname "$base")" -lvera -lvulkan -o "$tmp/check"

capture() {
    local lib=$1 label=$2
    echo "$label $(sha256sum "$lib")" >&2
    LD_LIBRARY_PATH="$(dirname "$lib")${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
        LD_PRELOAD="$lib${LD_PRELOAD:+:$LD_PRELOAD}" \
        "$tmp/check" "$label" "$lights" "$tmp/reference.rgba" >>"$tmp/edges.csv"
}
echo 'mode,mask,lights,warmup,frames,x,y,width,height,pixel_samples,temporal_pairs,mae,rmse,signed_mean,any_gt8_pct,temporal_rms,reference_temporal_rms,residual_delta_rms' >"$tmp/edges.csv"
capture "$base" reference
capture "$base" original
if [[ -n $testlib ]]; then capture "$testlib" rotated; fi
cat "$tmp/edges.csv"
