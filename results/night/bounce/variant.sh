#!/usr/bin/env bash
# Separate test library. Additional cardinal samples on a failed reprojection.
set -euo pipefail
cd "$(dirname "$0")/../../.."
src=build/night/bounce/edge-source
mkdir -p "$src"
cp -R CMakeLists.txt cmake include src shaders tools "$src/"
python3 - "$src/shaders/direct_lights.slang" <<'PY'
from pathlib import Path
import sys

p = Path(sys.argv[1])
s = p.read_text()
start = '            reuseLamp(r,q,clip.w,p,n,material,6,rng+33);'
end = '            reuseLamp(r,q+int2(-d.y,d.x),clip.w,p,n,material,4,rng+35);'
if s.count(start) != 1 or s.count(end) != 1:
    raise ValueError("DI shader changed")
s = s.replace(start, start + """
            bool rejected = r.count == count;""")
s = s.replace(end, end + """
            if (rejected) {
                // The original two taps always have nonzero x and y offsets.
                // Rotate two additional axial taps to recover 1 px structures.
                uint phase = (seed + camera.controls.y) & 3u;
                int2 e = ((phase & 1u) != 0u) ? int2(0,1) : int2(1,0);
                if ((phase & 2u) != 0u) e = -e;
                reuseLamp(r,q+e,clip.w,p,n,material,4,rng+36);
                reuseLamp(r,q+int2(-e.y,e.x),clip.w,p,n,material,4,rng+37);
            }""")
p.write_text(s)
PY
cmake -G Ninja -S "$src" -B build/night/bounce/rotated -DCMAKE_BUILD_TYPE=Release -DVERA_VIEWER=OFF -DBUILD_TESTING=OFF
cmake --build build/night/bounce/rotated --target vera-bench -j6
