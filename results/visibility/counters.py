"""Audit fast GI visibility decisions in an untimed copy of Vera.

From the repo root, with CMake, Slang, Ninja, FFmpeg and NumPy available:
    python3 results/visibility/counters.py > results/visibility/counters.csv

For every selected previous-frame sample, trace the visibility ray even if
production would have skipped it. Only production decisions affect nextGI.
Red encodes flags, green and blue hold the upper bound of the largest RGB
channel change from rejecting a skipped, blocked sample, before filtering.
The bound rounds up to 1/256 of an RGB8 level. All sky channels are zero.
"""
import csv
import os
from pathlib import Path
import shutil
import subprocess
import sys

import numpy as np

ROOT = Path("build/visibility/counters")
SOURCE = ROOT / "source"
BIN = ROOT / "bin"
VIEWS = ("corner", "canopy", "street", "travel")
WIDTH, HEIGHT = 3440, 1440


def replace(shader, original, changed):
    path = SOURCE / "shaders" / (shader + ".slang")
    text = path.read_text()
    if text.count(original) != 1:
        raise RuntimeError(f"Expected one instrumentation site in {shader}: {original}")
    path.write_text(text.replace(original, changed))


def instrument():
    for directory in ("cmake", "include", "src", "tools", "shaders"):
        shutil.copytree(directory, SOURCE / directory, dirs_exist_ok=True,
                        ignore=shutil.ignore_patterns("__pycache__"))
    shutil.copy("CMakeLists.txt", SOURCE)
    replace("coherent", "float4(.63,.76,.89,1)", "float4(0,0,0,1)")
    # Preserve the original validate branch and fallback. Querying an otherwise
    # skipped ray must never cause a change to the record consumed next frame.
    replace("restir", "    if (validate) {", """
    bool auditWinner = r.path.age != 0;
    bool auditBlocked = false;
    if (auditWinner) auditBlocked = occludedGI(origin,r.path.dir,limit);
    bool auditSkippedBlock = auditWinner && !validate && auditBlocked;
    float3 auditDelta = impact * 255.0;
    float auditMax = max(auditDelta.r,max(auditDelta.g,auditDelta.b));
    float auditFixed = auditSkippedBlock ? ceil(auditMax*256.0) : 0.0;
    bool auditOverflow = !(auditFixed >= 0.0 && auditFixed <= 65535.0);
    uint auditCode = auditOverflow ? 0u : uint(auditFixed);
    uint auditFlags = 1u | (auditWinner ? 2u : 0u) | (validate ? 4u : 0u) |
                       (auditBlocked ? 8u : 0u) | (writer ? 16u : 0u) |
                       (writesGI(pixel) ? 32u : 0u) | (auditOverflow ? 64u : 0u);
    if (validate) {""")
    replace("restir", "        if (occludedGI(origin,r.path.dir,limit)) {",
            "        if (auditBlocked) {")
    replace("restir", "    return result;", """
    // A validated blocker must restore the fresh path. Unchecked winners
    // should survive in the output but never appear in the next reservoir.
    bool auditRetained = auditWinner && !(validate && auditBlocked);
    if ((r.path.age != 0) != auditRetained) auditFlags |= 128u;
    return float3(auditFlags,auditCode & 255u,auditCode >> 8u)/255.0;""")
    replace("reconstruct", "outputColor[pixel] = float4(result,1);",
            "outputColor[pixel] = source.Load(int3(pixel,0));")


def capture():
    with (ROOT / "build.log").open("w") as log:
        for command in (["cmake", "-G", "Ninja", "-S", SOURCE, "-B", BIN,
                         "-DCMAKE_BUILD_TYPE=Release", "-DVERA_VIEWER=OFF", "-DBUILD_TESTING=OFF",
                         "-UVERA_GI_VISIBILITY_LIMIT"],
                        ["cmake", "--build", BIN, "--target", "vera-bench", "-j8"]):
            subprocess.run(command, check=True, stdout=log, stderr=log)
    env = {**os.environ, "BISTRO_BENCH": str(BIN / "vera-bench"), "BISTRO_RESULTS": str(ROOT),
           "BISTRO_PPM_DIR": str(ROOT), "BISTRO_WARMUP": "96", "BISTRO_FRAMES": "15",
           "BISTRO_MODES": "fast"}
    subprocess.run(["bash", "tools/bistro_bench.sh", *VIEWS], check=True, env=env, stdout=sys.stderr)


def decode(view, rgb):
    flags = rgb[:, :, 0]
    surface, winner, validated, blocked, writer, owner = ((flags & bit) != 0 for bit in (1, 2, 4, 8, 16, 32))
    skipped = winner & ~validated
    missed = skipped & blocked
    code = rgb[:, :, 1].astype(np.uint16) | (rgb[:, :, 2].astype(np.uint16) << 8)
    if np.any(skipped & writer):
        raise RuntimeError(f"{view}: skipped visibility for a history writer")
    if np.any(writer != owner):
        raise RuntimeError(f"{view}: writer decision disagrees with history ownership")
    if np.any(flags & 128):
        raise RuntimeError(f"{view}: inconsistent winner after visibility fallback")
    if np.any(flags & 64) or np.any(rgb[~surface]):
        raise RuntimeError(f"{view}: impact overflow or invalid sky data")
    if code.max() > 12 * 256:
        raise RuntimeError(f"{view}: skipped blocker exceeded the default 12-level limit")
    if not winner.any() or np.any((validated | blocked) & ~winner) or np.any(code[~missed]):
        raise RuntimeError(f"{view}: inconsistent visibility flags or impact")
    # A complete surface quad has exactly one writer. A mixed quad may have a
    # sky owner, whose zero record is intentionally absent from the counters.
    h, w = surface.shape
    shape = (h // 2, 2, w // 2, 2)
    writers = writer.reshape(shape).sum(axis=(1, 3))
    full = surface.reshape(shape).all(axis=(1, 3))
    if np.any(writers > 1) or np.any(writers[full] != 1):
        raise RuntimeError(f"{view}: invalid 2x2 writer distribution")
    count = np.count_nonzero
    return {
        "view": view, "surface_pixels": count(surface), "sky_pixels": count(~surface),
        "history_winners": count(winner), "visibility_queries": count(validated),
        "skipped": count(skipped), "skipped_pct_winners": round(100 * count(skipped) / count(winner), 5),
        "blocked_all_winners": count(blocked), "blocked_validated": count(blocked & validated),
        "blocked_skipped": count(missed),
        "blocked_pct_skipped": round(100 * count(missed) / count(skipped), 5) if skipped.any() else 0,
        "surface_writers": count(writer), "writer_winners": count(writer & winner),
        "skipped_writers": count(skipped & writer),
        "blocked_skipped_max_rgb8_upper": int(code.max()) / 256,
    }


def read(view):
    stem = ROOT / f"{view}-fast"
    log = stem.with_suffix(".log").read_text().split()
    if not {"full_rate_gi=fast", "3440x1440", "frames=15", "warmup=96", "jitter=1"}.issubset(log):
        raise RuntimeError(f"{view}: unexpected camera or renderer path")
    with stem.with_suffix(".csv").open() as file:
        rows = list(csv.DictReader(file))
        if len(rows) != 15 or any(row["missing"] != "0" or row["upload_failures"] != "0"
                                  or row["mask"] != "15" or any(float(row[r]) != 1 for r in
                                  ("shadow", "reflection", "ao", "gi")) for row in rows):
            raise RuntimeError(f"{view}: incomplete full-rate run")
    with stem.with_suffix(".ppm").open("rb") as file:
        if [file.readline().strip() for _ in range(3)] != [b"P6", b"3440 1440", b"255"]:
            raise RuntimeError(f"{view}: unexpected image header")
        return decode(view, np.fromfile(file, dtype=np.uint8).reshape(HEIGHT, WIDTH, 3))


if __name__ == "__main__":
    instrument()
    capture()
    rows = [read(view) for view in VIEWS]
    out = csv.DictWriter(sys.stdout, fieldnames=rows[0].keys(), lineterminator="\n")
    out.writeheader()
    out.writerows(rows)
