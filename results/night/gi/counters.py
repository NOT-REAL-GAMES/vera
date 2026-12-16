"""Audit Fast ReSTIR GI while ReSTIR DI is active at native 3440 x 1440.

python3 results/night/gi/counters.py >results/night/gi/counters.csv

This untimed build probes every skipped GI visibility ray, while only the
production visibility decisions affect the next frame. DI selection, its
spatial filter and both reservoir updates stay active. Read one snapshot
per static pose after the same 96+15 frames used for the DI counters.
"""
import argparse
import csv
import os
from pathlib import Path
import shutil
import subprocess
import sys

import numpy as np

ROOT = Path("build/night/gi/counters")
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
    # Red holds the pre-fallback decisions. Only the normal validate branch
    # may reject a path. The extra query for a skipped winner is read-only.
    replace("restir", """    if (validate) {
        if (occludedGI(origin,r.path.dir,limit)) {""", """
    bool auditWinner = r.path.age != 0;
    bool auditBlocked = false;
    if (auditWinner) auditBlocked = occludedGI(origin,r.path.dir,limit);
    uint auditFlags = 1u | (r.count>1 ? 2u : 0u) | (auditWinner ? 4u : 0u) |
                      (validate ? 8u : 0u) | (auditBlocked ? 16u : 0u) | (writer ? 32u : 0u);
    if (validate) {
        if (auditBlocked) {""")
    # Green carries the retained age (zero means fresh). Blue rounds the
    # pre-fallback maximum channel difference from fresh up to RGB8 levels.
    replace("restir", "    return result;", """
    float peak = max(impact.r,max(impact.g,impact.b));
    return float3(auditFlags,r.path.age,ceil(255.0*saturate(peak)))/255.0;""")
    replace("reconstruct", "outputColor[pixel] = float4(result,1);",
            "outputColor[pixel] = source.Load(int3(pixel,0));")


def build():
    instrument()
    with (ROOT / "build.log").open("w") as log:
        for command in (["cmake", "-G", "Ninja", "-S", SOURCE, "-B", BIN, "-DCMAKE_BUILD_TYPE=Release",
                         "-DVERA_VIEWER=OFF", "-DBUILD_TESTING=OFF", "-DVERA_GI_VISIBILITY_LIMIT=12"],
                        ["cmake", "--build", BIN, "--target", "vera-bench", "-j8"]):
            subprocess.run(command, check=True, stdout=log, stderr=log)


def capture():
    env = dict(os.environ, LD_LIBRARY_PATH=str(BIN.resolve()) + os.pathsep + os.getenv("LD_LIBRARY_PATH", ""))
    for view, (eye, target) in VIEWS.items():
        stem = ROOT / view
        with stem.with_suffix(".log").open("w") as log:
            subprocess.run([BIN / "vera-bench", "--scene", "build/bistro/exterior.vera", "--resident",
                            "--daylight", "--lights", RIG, "--deferred", "--compact", "--rt", "15",
                            "--fixed", "--restir-di", "--restir-fast", "--width", "3440", "--height", "1440",
                            "--scale", "100", "--temporal", "4", "--jitter", "--warmup", "96", "--frames", "15",
                            "--eye", *eye.split(), "--target", *target.split(), "--csv", stem.with_suffix(".csv"),
                            "--image", stem.with_suffix(".ppm")], check=True, env=env, stdout=log)


def decode(view, rgb):
    flags, age, peak = rgb.transpose(2, 0, 1)
    surface, proposal, winner, queried, blocked, writer = ((flags & bit) != 0 for bit in (1, 2, 4, 8, 16, 32))
    skipped = winner & ~queried
    used = age > 0
    if np.any(flags > 63) or np.any(rgb[~surface]) or np.any(age > 3):
        raise RuntimeError(f"{view}: invalid flags, sky pixels or age")
    if (not used.any() or np.any(winner & ~proposal) or np.any((queried | blocked) & ~winner)
            or np.any(used != (winner & ~(queried & blocked)))):
        raise RuntimeError(f"{view}: inconsistent proposal, visibility or reuse")
    if np.any(skipped & (writer | (peak > 12))):
        raise RuntimeError(f"{view}: unchecked history writer or impact above the 12-level limit")
    count = np.count_nonzero
    surfaces = count(surface)
    return {
        "view": view, "surface_pixels": surfaces, "sky_pixels": count(~surface),
        "accepted_history_proposals": count(proposal), "history_winners": count(winner),
        "visibility_queries": count(queried), "queries_pct_surfaces": round(100 * count(queried) / surfaces, 5),
        "skipped": count(skipped), "skipped_pct_winners": round(100 * count(skipped) / count(winner), 5),
        "blocked_validated": count(blocked & queried), "blocked_skipped": count(blocked & skipped),
        "reused": count(used), "reused_pct_surfaces": round(100 * count(used) / surfaces, 5),
        "reused_gt1_rgb8": count(used & (peak > 1)), "reused_writers": count(used & writer),
        "skipped_writers": count(skipped & writer),
        "age_1": count(age == 1), "age_2": count(age == 2), "age_3": count(age == 3),
    }


def read(view):
    stem = ROOT / view
    log = stem.with_suffix(".log").read_text().split()
    if not {"warmup=96", "frames=15", "3440x1440", "scale=100", "temporal=4", "jitter=1", "lights=427",
            "restir_di=1", "di_reference=0", "rt_override=restir-fast", "full_rate_gi=fast"}.issubset(log):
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
