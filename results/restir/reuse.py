"""Count actual ReSTIR visibility rays at one native café pose.

Run from the checkout with Slang, CMake, Ninja, FFmpeg and NumPy. Build
instrumented sources separately to keep all counters out of timed kernels.
"""
import csv
import os
from pathlib import Path
import shutil
import subprocess
import sys
import numpy as np

root = Path("build/restir/counters")
source = root / "source"
binary = root / "bin"
for subdir in ("cmake", "include", "src", "tools", "shaders"):
    shutil.copytree(subdir, source / subdir, dirs_exist_ok=True,
                    ignore=shutil.ignore_patterns("__pycache__"))
shutil.copy("CMakeLists.txt", source)


def replace(shader, original, changed):
    path = source / "shaders" / (shader + ".slang")
    text = path.read_text()
    if text.count(original) != 1:
        raise RuntimeError(f"Expected a single instrumentation site in {shader}")
    path.write_text(text.replace(original, changed))


# Capture the count before any fallback. The second channel counts actual
# visibility calls. The third identifies reconnected paths surviving them.
replace("coherent", "float4(.63,.76,.89,1)", "float4(0,0,0,1)")
replace("restir", "if (validate) {",
        "uint proposals = r.count; uint checked = validate ? 1u : 0u; if (validate) {")
replace("restir", "return result;",
        "return float3(proposals,checked,r.path.age)/255.0;")
replace("reconstruct", "outputColor[pixel] = float4(result,1);",
        "outputColor[pixel] = source.Load(int3(pixel,0));")
with (root / "build.log").open("w") as log:
    subprocess.run(["cmake", "-G", "Ninja", "-S", source, "-B", binary, "-DCMAKE_BUILD_TYPE=Release",
                    "-DVERA_VIEWER=OFF", "-DBUILD_TESTING=OFF", "-DVERA_GI_VISIBILITY_LIMIT=0"],
                   check=True, stdout=log, stderr=log)
    subprocess.run(["cmake", "--build", binary, "--target", "vera-bench", "-j8"],
                   check=True, stdout=log, stderr=log)
env = {**os.environ, "BISTRO_BENCH": str(binary / "vera-bench"), "BISTRO_RESULTS": str(root),
       "BISTRO_PPM_DIR": str(root), "BISTRO_WARMUP": "96", "BISTRO_FRAMES": "15",
       "BISTRO_MODES": "restir fast"}
subprocess.run(["bash", "tools/bistro_bench.sh", "corner"], check=True, env=env, stdout=sys.stderr)
out = csv.writer(sys.stdout, lineterminator="\n")
out.writerow(["mode", "surface_pixels", "accepted_history_proposals", "visibility_queries", "reused",
              "blocked", "age_1", "age_2", "age_3"])
for mode in ("restir", "fast"):
    stem = root / ("corner-" + mode)
    assert "full_rate_gi=" + mode in stem.with_suffix(".log").read_text().split()
    with stem.with_suffix(".ppm").open("rb") as file:
        assert [file.readline().strip() for _ in range(3)] == [b"P6", b"3440 1440", b"255"]
        count, checked, age = np.fromfile(file, dtype=np.uint8).reshape(3440 * 1440, 3).T
    covered = np.count_nonzero(count)
    tested = int(checked.sum())
    used = np.count_nonzero(age)
    assert count.max() <= (3 if mode == "restir" else 2) and checked.max() == 1 and age.max() <= 3
    assert 0 < used <= tested <= covered and np.all((age == 0) | (checked == 1))
    assert np.all((checked == 0) | (count > 1))
    out.writerow([mode, covered, int(count.sum()) - covered, tested, used, tested - used,
                  *(np.count_nonzero(age == i) for i in (1, 2, 3))])
