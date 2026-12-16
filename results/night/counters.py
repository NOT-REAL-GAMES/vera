"""Count actual point-light visibility queries on the last frame of each replay.

python3 results/night/counters.py >results/night/counters.csv

Only the isolated build is instrumented. Timings from that build are invalid.
Each nonzero R byte denotes a surface. Bits 1/2/3 denote queried, visible
and history winner, and G/B hold the low/high bytes of the zero-based light
ID. An unqueried surface has R=1, including cells with no light. Sky is black.
"""
import argparse
import csv
import os
from pathlib import Path
import shutil
import subprocess
import sys

import numpy as np

ROOT = Path("build/night/counters")
SOURCE = ROOT / "source"
BIN = ROOT / "bin"
VIEWS = ("corner", "street", "canopy")


def replace(shader, original, changed):
    path = SOURCE / "shaders" / (shader + ".slang")
    code = path.read_text()
    if code.count(original) != 1:
        raise RuntimeError(f"Expected one instrumentation site in {shader}: {original}")
    path.write_text(code.replace(original, changed))


def instrument():
    for directory in ("cmake", "include", "src", "tools", "shaders"):
        shutil.copytree(directory, SOURCE / directory, dirs_exist_ok=True,
                        ignore=shutil.ignore_patterns("__pycache__"))
    shutil.copy("CMakeLists.txt", SOURCE)
    # Preserve candidate generation, shadow tests and all nextDI writes. The
    # early return for an empty cell still returns zero. Store the surface
    # bit separately in the final output to distinguish empty cells from sky.
    replace("direct_lights", """    if (!visible) return 0;
    return direct(s,v,r.lamp.direction)*r.lamp.radiance*W;""", """
    uint auditFlags = (W>0 ? 2u : 0u) | (visible ? 4u : 0u) | (r.age>0 ? 8u : 0u);
    uint auditID = W>0 ? r.lamp.slot : 0u;
    return float3(auditFlags,auditID & 255u,auditID >> 8u)/255.0;""")
    replace("coherent", "    local = filterLocal(local,a.world,s.base_color,n,a.material,tid,filterLight);",
            "    float3 audit = local + float3(1.0/255.0,0,0);")
    replace("coherent", "float4(lerp(float3(.085,.13,.22),float3(.018,.034,.096),saturate(dir.y*1.65)),1)",
            "float4(0,0,0,1)")
    replace("coherent", "    targetColor[pixel] = float4(displayColor(diffuse*gi+reflection*f+lit),1);",
            """#if VERA_POINT_LIGHTS && VERA_DI_MODE != 2
    targetColor[pixel] = float4(audit,1);
#else
    targetColor[pixel] = float4(displayColor(diffuse*gi+reflection*f+lit),1);
#endif""")
    replace("reconstruct", "outputColor[pixel] = float4(result,1);",
            "outputColor[pixel] = source.Load(int3(pixel,0));")


def build():
    instrument()
    with (ROOT / "build.log").open("w") as log:
        for command in (["cmake", "-G", "Ninja", "-S", SOURCE, "-B", BIN, "-DCMAKE_BUILD_TYPE=Release",
                         "-DVERA_VIEWER=OFF", "-DBUILD_TESTING=OFF"],
                        ["cmake", "--build", BIN, "--target", "vera-bench", "-j8"]):
            subprocess.run(command, check=True, stdout=log, stderr=log)


def capture():
    # Reuse the performance harness's path, residency and sample-rate checks.
    env = {**os.environ, "BISTRO_BENCH": str(BIN / "vera-bench"), "BISTRO_RESULTS": str(ROOT),
           "BISTRO_PPM_DIR": str(ROOT), "BISTRO_WARMUP": "96", "BISTRO_FRAMES": "15"}
    with (ROOT / "capture.log").open("w") as log:
        subprocess.run(["bash", "results/night/bench.sh", *VIEWS], check=True, env=env, stdout=log)


def decode(view, mode, lights, rgb):
    flags = rgb[:, :, 0]
    surface, queried, visible, history = ((flags & bit) != 0 for bit in (1, 2, 4, 8))
    ids = rgb[:, :, 1].astype(np.uint16) | (rgb[:, :, 2].astype(np.uint16) << 8)
    if (np.any(flags > 15) or np.any(flags[~surface]) or np.any(ids[~queried]) or
            np.any((visible | history) & ~queried) or np.any(ids[queried] >= lights)):
        raise RuntimeError(f"{view}-{mode}: invalid flags or light ID")
    if not queried.any() or (mode == "base" and history.any()):
        raise RuntimeError(f"{view}-{mode}: no queries or unexpected history")
    count = np.count_nonzero
    queries = count(queried)
    blocked = queried & ~visible
    fresh = queried & ~history
    return {
        "view": view, "mode": mode, "lights": lights, "surface_pixels": count(surface),
        "sky_pixels": count(~surface), "no_query_surfaces": count(surface & ~queried),
        "queried_ids": count(np.bincount(ids[queried])), "visible_ids": count(np.bincount(ids[visible])),
        "queries": queries, "visible": count(visible), "occluded": count(blocked),
        "visible_pct": round(100 * count(visible) / queries, 5),
        "occluded_pct": round(100 * count(blocked) / queries, 5),
        "fresh_winners": count(fresh), "history_winners": count(history),
        "history_pct": round(100 * count(history) / queries, 5),
        "visible_fresh": count(fresh & visible), "visible_history": count(history & visible),
    }


def read(view, mode):
    stem = ROOT / f"{view}-{mode}"
    log = stem.with_suffix(".log").read_text().split()
    if not {"warmup=96", "frames=15", "3440x1440", f"restir_di={int(mode == 'di')}"}.issubset(log):
        raise RuntimeError(f"{stem}: unexpected capture settings")
    lights = int(next(item.split("=")[1] for item in log if item.startswith("lights=")))
    with stem.with_suffix(".ppm").open("rb") as f:
        if [f.readline().strip() for _ in range(3)] != [b"P6", b"3440 1440", b"255"]:
            raise RuntimeError(f"{stem}: unexpected PPM header")
        return decode(view, mode, lights, np.fromfile(f, np.uint8).reshape(1440, 3440, 3))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--build-only", action="store_true")
    action.add_argument("--skip-build", action="store_true")
    action.add_argument("--decode-only", action="store_true")
    args = parser.parse_args()
    if not args.skip_build and not args.decode_only:
        build()
    if args.build_only:
        sys.exit(0)
    if not args.decode_only:
        capture()
    rows = []
    for view in VIEWS:
        base, di = (read(view, mode) for mode in ("base", "di"))
        if base["surface_pixels"] != di["surface_pixels"] or base["lights"] != di["lights"]:
            raise RuntimeError(f"{view}: different geometry or light count")
        rows.extend([base, di])
    writer = csv.DictWriter(sys.stdout, fieldnames=rows[0].keys(), lineterminator="\n")
    writer.writeheader()
    writer.writerows(rows)
