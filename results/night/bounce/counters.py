"""Count secondary point-light shadows on one fresh diffuse ray per surface.

Run from the repo root with CMake, Ninja, Slang and NumPy available:
    python3 results/night/bounce/counters.py >results/night/bounce/counters.csv

Use the isolated executable for counters only. It keeps ReSTIR DI and shared
AO/GI, and replaces the final color filter with a pass-through. Each snapshot
is the capture after 96 warmup and 15 replay frames at a fixed native pose.
"""
import argparse
import csv
import os
from pathlib import Path
import shutil
import subprocess
import sys

import numpy as np

ROOT = Path("build/night/bounce/counters")
SOURCE = ROOT / "source"
BIN = ROOT / "bin"
RIG = Path("results/night/bistro.lights")
VIEWS = {
    "corner": ("-12 3.7 5", "-2.2 3.5 -1.3"),
    "street": ("14.6121 4.29315 -41.8093", "11.4306 3.5987 -32.3543"),
    "canopy": ("64 4.5 44", "73 7 38"),
}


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
    replace("coherent", "float4(lerp(float3(.085,.13,.22),float3(.018,.034,.096),saturate(dir.y*1.65)),1)",
            "float4(0,0,0,1)")
    # Private per-invocation state. Instrument only the bounce call, leaving
    # the primary DI shadow query and every path selection intact.
    replace("direct_lights", "uint2 lightCell(float3 p) {", """
static uint auditShadow = 0;
uint2 lightCell(float3 p) {""")
    replace("direct_lights", "    if (cell.y == 0) return 0;", """
    auditShadow = 64u;
    if (cell.y == 0) return 0;
    auditShadow |= 128u;""")
    replace("direct_lights", "    if (!lampVisible(p,p+geometric*.003,lamp)) return 0;", """
    auditShadow |= 4u;
    if (!lampVisible(p,p+geometric*.003,lamp)) return 0;
    auditShadow |= 8u;""")
    replace("coherent", "    float3 bounced = 0;", """    float3 auditBaseGI = gi;
    float3 bounced = 0;""")
    # Compare two tone-mapped colors with identical receiver, direct light,
    # reflection and AO. Red holds flags, green/blue the RGB mean delta.
    replace("coherent", "    targetColor[pixel] = float4(displayColor(diffuse*gi+reflection*f+lit),1);", """
#if VERA_POINT_LIGHTS && VERA_DI_MODE == 1
    uint flags = 1u | (giHit.distance>=0 ? 2u : 0u) | auditShadow;
    float3 delta = 0;
    if ((auditShadow & 8u) != 0) {
        float3 withBounce = displayColor(diffuse*gi+reflection*f+lit);
        float3 withoutBounce = displayColor(diffuse*auditBaseGI+reflection*f+lit);
        delta = abs(withBounce-withoutBounce);
    }
    float peak = 255.0*max(delta.r,max(delta.g,delta.b));
    flags |= (peak>1 ? 16u : 0u) | (peak>8 ? 32u : 0u);
    uint magnitude = uint(round((delta.r+delta.g+delta.b)*(65535.0/3.0)));
    targetColor[pixel] = float4(float3(flags,magnitude&255u,magnitude>>8u)/255.0,1);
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
    env = dict(os.environ, LD_LIBRARY_PATH=str(BIN.resolve()) + os.pathsep + os.getenv("LD_LIBRARY_PATH", ""))
    for view, (eye, target) in VIEWS.items():
        stem = ROOT / view
        with stem.with_suffix(".log").open("w") as log:
            subprocess.run([BIN / "vera-bench", "--scene", "build/bistro/exterior.vera", "--resident",
                            "--daylight", "--lights", RIG, "--deferred", "--compact", "--rt", "15",
                            "--fixed", "--restir-di", "--width", "3440", "--height", "1440",
                            "--scale", "100", "--temporal", "4", "--jitter", "--warmup", "96", "--frames", "15",
                            "--eye", *eye.split(), "--target", *target.split(), "--csv", stem.with_suffix(".csv"),
                            "--image", stem.with_suffix(".ppm")], check=True, env=env, stdout=log)


def decode(view, rgb):
    flags, lo, hi = rgb.transpose(2, 0, 1)
    surface, hit, queried, visible, gt1, gt8 = ((flags & bit) != 0 for bit in (1, 2, 4, 8, 16, 32))
    code = lo.astype(np.uint16) | (hi.astype(np.uint16) << 8)
    eligible, occupied = (flags & 64) != 0, (flags & 128) != 0
    if (np.any(rgb[~surface]) or np.any(eligible & ~hit) or np.any(occupied & ~eligible)
            or np.any(queried & ~occupied) or np.any(visible & ~queried)):
        raise RuntimeError(f"{view}: inconsistent surface, hit or secondary shadow flags")
    if not visible.any() or np.any(gt8 & ~gt1) or np.any(gt1 & ~visible) or np.any(code[~visible]):
        raise RuntimeError(f"{view}: missing visible lamp or inconsistent contribution")
    count = np.count_nonzero
    surfaces, hits, queries, observed = map(count, (surface, hit, queried, visible))
    # Mean absolute RGB difference before temporal filtering. The two packed
    # bytes map [0,1] to [0,65535], equivalent to 257 counts per RGB8 level.
    delta = float(code.sum()) / 257
    return {
        "view": view, "surface_pixels": surfaces, "sky_pixels": count(~surface),
        "gi_hits": hits, "gi_hit_pct_surfaces": round(100 * hits / surfaces, 5),
        "eligible_hits": count(eligible), "hits_in_nonempty_cells": count(occupied),
        "secondary_queries": queries, "queries_pct_surfaces": round(100 * queries / surfaces, 5),
        "queries_pct_hits": round(100 * queries / hits, 5),
        "visible": observed, "blocked": queries - observed,
        "visible_pct_queries": round(100 * observed / queries, 5),
        "visible_pct_surfaces": round(100 * observed / surfaces, 5),
        "any_gt1_rgb8": count(gt1), "any_gt8_rgb8": count(gt8),
        "any_gt1_pct_surfaces": round(100 * count(gt1) / surfaces, 5),
        "any_gt8_pct_surfaces": round(100 * count(gt8) / surfaces, 5),
        "mean_abs_rgb8_surfaces": round(delta / surfaces, 5),
        "mean_abs_rgb8_visible": round(delta / observed, 5),
    }


def read(view):
    stem = ROOT / view
    log = stem.with_suffix(".log").read_text().split()
    if not {"warmup=96", "frames=15", "3440x1440", "scale=100", "temporal=4", "jitter=1", "lights=427",
            "restir_di=1", "di_reference=0", "rt_override=none", "full_rate_gi=shared"}.issubset(log):
        raise RuntimeError(f"{view}: unexpected settings or shader fallback")
    with stem.with_suffix(".csv").open() as f:
        rows = list(csv.DictReader(f))
        if len(rows) != 15 or any(row["missing"] != "0" or row["upload_failures"] != "0"
                                  or row["mask"] != "15" or any(float(row[k]) != 1 for k in
                                  ("shadow", "reflection", "ao", "gi")) for row in rows):
            raise RuntimeError(f"{view}: incomplete full-rate run")
    with stem.with_suffix(".ppm").open("rb") as f:
        if [f.readline().strip() for _ in range(3)] != [b"P6", b"3440 1440", b"255"]:
            raise RuntimeError(f"{view}: unexpected PPM header")
        return decode(view, np.fromfile(f, np.uint8).reshape(1440, 3440, 3))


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
    rows = [read(view) for view in VIEWS]
    writer = csv.DictWriter(sys.stdout, fieldnames=rows[0].keys(), lineterminator="\n")
    writer.writeheader()
    writer.writerows(rows)
