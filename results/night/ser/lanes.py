"""Measure actual subgroup regrouping on the 32-lane 4080 in an untimed copy.

python3 -B results/night/ser/lanes.py >results/night/ser/lanes.csv
Ballots around the same point in the no-SER control must agree. Keep
the main shading workload and reservoir writes, reuse the already-consumed
RGB32 scratch at each invocation's own pixel to return counters to the host.
"""
import argparse
import csv
import os
from pathlib import Path
import shutil
import subprocess
import sys

import numpy as np
from bench import MODES, POSES, RIG, SCENE

ROOT = Path("build/ser/lanes")
SOURCE = ROOT / "source"
BIN = ROOT / "bin"
DUMP = ROOT / "lanes.bin"
PROFILE = """
#if VERA_RAYGEN
static uint3 audit = 0;
uint activePeers(uint key, uint bits) {
    uint lanes = WaveActiveBallot(true).x;
    uint equal = lanes;
    [unroll] for(uint i=0;i<bits;i++) {
        bool one = (key & (1u<<i)) != 0;
        uint set = WaveActiveBallot(one).x;
        equal &= one ? set : ~set;
    }
    return countbits(equal) | (countbits(lanes)<<8);
}
void auditReorder(uint key, uint bits) {
    uint2 xy = DispatchRaysIndex().xy;
    uint id = xy.y*camera.controls.z + xy.x;
    uint leader = WaveReadLaneFirst(id);
    uint before = activePeers(key,bits);
#if VERA_SER_MODE != 0
    ReorderThread(key,bits);
#endif
    uint after = activePeers(key,bits);
    uint first = WaveReadLaneFirst(leader);
    uint mixed = uint(any(WaveActiveBallot(leader!=first)!=0));
    audit = uint3(before,after,mixed);
}
#endif
"""


def replace(name, old, new):
    path = SOURCE / name
    code = path.read_text()
    if code.count(old) != 1:
        raise ValueError(f"Missing unique probe in {name} at {old}")
    path.write_text(code.replace(old, new))


def instrument():
    for directory in ("cmake", "include", "src", "tools", "shaders"):
        shutil.copytree(directory, SOURCE / directory, dirs_exist_ok=True,
                        ignore=shutil.ignore_patterns("__pycache__"))
    shutil.copy("CMakeLists.txt", SOURCE)
    for shader in ("coherent", "direct_lights", "restir"):
        path = SOURCE / "shaders" / (shader + ".slang")
        path.write_text(path.read_text().replace("ReorderThread(", "auditReorder("))
    cs = "shaders/coherent.slang"
    replace(cs, "#elif VERA_SER_MODE == 5", "#elif VERA_SER_MODE == 5 || (VERA_RAYGEN && VERA_SER_MODE == 0)")
    replace(cs, "]] ByteAddressBuffer resolvedDI;", "]] RWByteAddressBuffer resolvedDI;")
    replace(cs, '#include "direct_lights.slang"', PROFILE + '\n#include "direct_lights.slang"')
    replace(cs, "targetColor[pixel] = float4(result,1);", """targetColor[pixel] = float4(result,1);
#if VERA_RAYGEN
    resolvedDI.Store3((pixel.y*camera.controls.z+pixel.x)*12u,audit);
#endif""")
    replace(cs, "if (primitive == 0xffffffffu) nextDI[index] = 0;",
            "if (primitive == 0xffffffffu) { nextDI[index] = 0; resolvedDI.Store3(index*12u,uint3(0)); }")
    replace("CMakeLists.txt", "-capability spvShaderInvocationReorderNV",
            "-capability spvShaderInvocationReorderNV -capability spvGroupNonUniformBallot")
    cpp = "src/world.cpp"
    replace(cpp, '#include "world.hpp"', '#include "world.hpp"\n#include <cstdio>')
    replace(cpp, "resolvedDI.init(c, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);",
            "resolvedDI.init(c, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);")
    replace(cpp, "ready.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;",
            "ready.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;")
    # The renderer waits for the final timeline value before destroying the world.
    replace(cpp, "    ~Impl() {", """    ~Impl() {
        if (resolvedDI.mapped) {
            if (auto file = std::fopen("build/ser/lanes/lanes.bin", "wb")) {
                std::fwrite(resolvedDI.mapped, 1, resolvedDI.size, file);
                std::fclose(file);
            }
        }""")


def build():
    instrument()
    with (ROOT / "build.log").open("w") as log:
        for command in (["cmake", "-G", "Ninja", "-S", SOURCE, "-B", BIN, "-DCMAKE_BUILD_TYPE=Release",
                         "-DVERA_VIEWER=OFF", "-DBUILD_TESTING=OFF", "-DVERA_SER=ON"],
                        ["cmake", "--build", BIN, "--target", "vera-bench", "-j6"]):
            subprocess.run(command, check=True, stdout=log, stderr=log)
        for i in range(len(MODES) - 1):
            module = BIN / "generated" / f"rgNight{i}.spv"
            subprocess.run(["spirv-val", "--target-env", "vulkan1.4", module], check=True)
            asm = subprocess.check_output(["spirv-dis", module], text=True)
            if asm.count("OpReorderThreadWithHintNV") != int(i != 0):
                raise ValueError(f"unexpected reorder count in {module}")


def measure(mode, view):
    env = dict(os.environ, LD_LIBRARY_PATH=str(BIN.resolve()) + os.pathsep + os.getenv("LD_LIBRARY_PATH", ""))
    DUMP.unlink(missing_ok=True)
    with (ROOT / f"{view}-{mode}.log").open("w") as log:
        subprocess.run([BIN / "vera-bench", "--scene", SCENE, "--resident", "--daylight", "--lights", RIG,
                        "--deferred", "--compact", "--width", "3440", "--height", "1440", "--scale", "100",
                        "--temporal", "4", "--jitter", "--rt", "15", "--fixed", "--restir-di", "--restir-fast",
                        "--warmup", "32", "--frames", "16", "--ser", mode, *POSES[view].split()],
                       check=True, env=env, stdout=log)
    raw = np.fromfile(DUMP, dtype="<u4").reshape(3440 * 1440, 3)
    before, after, mixed = raw[raw[:, 0] != 0].T
    if not (before.size and mixed.max() <= 1):
        raise ValueError("invalid subgroup counters")
    if mode == "raygen" and (np.any(before != after) or mixed.any()):
        raise ValueError("unstable control subgroup")
    stats = [view, mode, len(before), round(100 * mixed.mean(), 3)]
    for value in (before, after):
        equal = value & 255
        total = value >> 8
        if not np.all((equal >= 1) & (equal <= total) & (total <= 32)):
            raise ValueError("invalid lane count")
        stats.extend(round(float(x.mean()), 3) for x in (total, equal, 100 * (equal == total)))
    return stats


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-only", action="store_true")
    parser.add_argument("--skip-build", action="store_true")
    parser.add_argument("--views", choices=POSES, nargs="+", default=["corner"])
    parser.add_argument("--modes", choices=MODES[1:], nargs="+", default=MODES[1:])
    args = parser.parse_args()
    if not args.skip_build:
        build()
    if not args.build_only:
        writer = csv.writer(sys.stdout, lineterminator="\n")
        writer.writerow(["view", "mode", "invocations", "mixed_origin_pct", "active_before", "matching_before",
                         "uniform_pct_before", "active_after", "matching_after", "uniform_pct_after"])
        for view in args.views:
            for mode in args.modes:
                writer.writerow(measure(mode, view))
                sys.stdout.flush()
