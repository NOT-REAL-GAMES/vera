"""Count queries in the independent AO variant at the four benchmark screenshot poses.

Run from the repository root with Slang on PATH and NumPy available. Never use
this separate diagnostic build to measure frame time. The render target stores
query counts and hit bits in lieu of shaded color. Preserve projection jitter
while bypassing the last temporal blend so the integer counters survive readback.
"""
from pathlib import Path
import csv
import os
import shutil
import subprocess
import sys
import numpy as np

tmp = Path("build/coherence/counters")
src = tmp / "source"
out = tmp / "binary"
src.mkdir(parents=True, exist_ok=True)
for directory in ("src", "include", "shaders", "tools", "cmake"):
    shutil.copytree(directory, src / directory, dirs_exist_ok=True, ignore=shutil.ignore_patterns("__pycache__"))
shutil.copy("CMakeLists.txt", src)


def change(shader, old, replacement):
    path = src / "shaders" / (shader + ".slang")
    code = path.read_text()
    assert code.count(old) == 1, (shader, old)
    path.write_text(code.replace(old, replacement))


change("lighting", "float3 sunDirection() {", "static uint issued=0, tested=0, rejected=0;\nfloat3 sunDirection() {")
change("lighting", "q.TraceRayInline(world,flags,0xff,ray);", "issued++; q.TraceRayInline(world,flags,0xff,ray);")
change("lighting", "if (sampleBaseArray(rec.w & materialMask,uv).a < 0.5) return false;",
       "tested++; if (sampleBaseArray(rec.w & materialMask,uv).a < 0.5) { rejected++; return false; }")
change("coherent", "float4(.63,.76,.89,1)", "float4(0,0,0,1)")
change("coherent", "targetColor[pixel] = float4(displayColor(diffuse*gi+reflection*f+lit),1);",
       """\n#if VERA_INDEPENDENT_AO
    targetColor[pixel] = float4(
    float(issued + (reflHit.distance>=0?8u:0u) + (giHit.distance>=0?16u:0u)
        + (ao.distance>=0?32u:0u) + (dot(n,sunDirection())>0?64u:0u))/255,
    float(tested)/255, float(rejected)/255, 1);
#endif""")
change("reconstruct", "outputColor[pixel] = float4(result,1);",
       "outputColor[pixel] = source.Load(int3(pixel,0));")
with (tmp / "compile.log").open("w") as log:
    for command in (["cmake", "-S", src, "-B", out, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                     "-DBUILD_TESTING=OFF", "-DVERA_VIEWER=OFF"],
                    ["cmake", "--build", out, "--target", "vera-bench", "-j10"]):
        subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True)
# Replay exactly the native full-rate camera script, including 240+1000 frames.
env = {**os.environ, "BISTRO_RESULTS": str(tmp), "BISTRO_PPM_DIR": str(tmp), "BISTRO_MODES": "rt",
       "BISTRO_BENCH": str(out / "vera-bench"), "BISTRO_INDEPENDENT_AO": "1",
       "BISTRO_WARMUP": "240", "BISTRO_FRAMES": "1000"}
subprocess.run(["bash", "tools/bistro_bench.sh"], env=env, stdout=sys.stderr, check=True)
write = csv.writer(sys.stdout, lineterminator="\n")
write.writerow(("view","pixels","surfaces","sun_queries","reflections","ao","gi","queries",
                "per_pixel","per_surface","reflection_hits","ao_hits","gi_hits","alpha_tests","alpha_rejected"))
for view in ("corner","street","canopy","travel"):
    with (tmp / (view + "-rt.ppm")).open("rb") as f:
        assert f.readline() == b"P6\n" and f.readline() == b"3440 1440\n" and f.readline() == b"255\n"
        flags, tested, rejected = np.fromfile(f, dtype=np.uint8).reshape(-1,3).T
    assert tested.max() < 255 and (rejected <= tested).all()
    count = flags & 7
    assert np.isin(count, [0,3,4]).all() and np.array_equal(count==4, (flags & 64)!=0)
    visible = np.count_nonzero(count)
    total = int(count.sum())
    sun = np.count_nonzero(count==4)
    assert total == 3*visible + sun and visible > 0
    write.writerow((view,count.size,visible,sun,visible,visible,visible,total,
                    round(total/count.size,5),round(total/visible,5),
                    *(np.count_nonzero(flags & bit) for bit in (8,32,16)),tested.sum(),rejected.sum()))
