#!/usr/bin/env bash
# Untimed comparison. The two builds must share the same public Vera ABI.
set -euo pipefail
cd "$(dirname "$0")/../.."
if [[ $# -gt 1 || (${1:-} && ${1:-} != --direct-only) ]]; then
    echo 'Usage: bash results/visibility/quality.sh [--direct-only]' >&2
    exit 2
fi
strict=$(realpath -e "${STRICT_BIN:-build/visibility/strict}/libvera.so")
fast=$(realpath -e "${BIN:-build}/libvera.so")
if [[ "$strict" -ef "$fast" ]]; then
    echo 'Expected separate strict and fast Vera libraries.' >&2
    exit 1
fi
mkdir -p build/visibility/quality
tmp=$(mktemp -d build/visibility/quality/run.XXXXXXXX)
trap 'rm -rf -- "$tmp"' EXIT
"${CXX:-c++}" -std=c++23 -O3 -Iinclude results/visibility/quality.cpp -L"$(dirname "$fast")" \
    -lvera -lvulkan -o "$tmp/check"
# Run each library in a fresh process. Avoid loading symbols from the other build.
run_quality() {
    local lib=$1
    shift
    LD_LIBRARY_PATH="$(dirname "$lib")${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
        LD_PRELOAD="$lib${LD_PRELOAD:+:$LD_PRELOAD}" "$tmp/check" "$@"
}
printf '# Strict %s\n# Fast %s\n' "$strict" "$fast"
run_quality "$strict" strict > "$tmp/strict.rgba"
run_quality "$fast" compare "$@" < "$tmp/strict.rgba"
