#!/usr/bin/env python3
"""Compare two Vera builds on identical nighttime Bistro camera motion, from the repo root."""
import argparse
from pathlib import Path

from kru_bistro import POSES, RIG, SCENE, digest, run, summarize, table


def reference_poses(frames, previous=False):
    """Hold the exact float32 dolly positions used by vera-bench at three points."""
    import numpy as np
    route = POSES["travel"].split()

    def vec(flag):
        i = route.index(flag)+1
        return np.array(route[i:i+3], dtype=np.float32)

    for anchor in (frames//8, frames//4, 3*frames//8):
        index = anchor - int(previous)
        step = 2*index
        delta = np.float32(step/(frames-1))*vec("--dolly")
        pose = " ".join(flag+" "+" ".join(str(float(v)) for v in vec(flag)+delta)
                        for flag in ("--eye", "--target"))
        yield index, f"{pose} --time {step/120}"


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("mode", choices=["perf", "capture"])
    p.add_argument("--before", type=Path, required=True, help="Directory with original vera-bench and libvera.so.0")
    p.add_argument("--after", type=Path, default=Path("build"))
    p.add_argument("--out", type=Path, help="Defaults to results/night/kru-rays or results/night/kru-motion")
    p.add_argument("--raw", type=Path, help="Scratch directory (28 GiB or 58 GiB for the ray study)")
    p.add_argument("--ray-study", action="store_true",
                   help="Compare original, updated KRU and KRU with ray denoising at three presets")
    p.add_argument("--pairs", type=int, default=2, help="Paired timing trials, reversing order each time")
    p.add_argument("--frames", type=int, default=600)
    p.add_argument("--warmup", type=int, default=120)
    args = p.parse_args()
    if args.frames < 3 or args.warmup < 0 or args.pairs < 1:
        p.error("Expected at least three frames, nonnegative warmup and at least one trial")
    if args.mode == "capture" and not args.raw:
        p.error("Specify --raw for capture")
    if args.mode == "capture" and args.ray_study and (args.frames < 8 or args.frames % 2):
        p.error("Ray study capture requires an even number of frames, at least eight")
    args.out = args.out or Path("results/night/kru-rays" if args.ray_study else "results/night/kru-motion")
    args.scene = SCENE
    builds = {"old": args.before}
    if args.ray_study:
        builds["kru"] = args.after
    builds["new"] = args.after

    def denoise(version):
        if args.ray_study and version != "old":
            return version == "new"
        return None

    ids = {v: "sha256 " + " ".join(f"{f.name}={digest(f)}" for f in
           [b/"vera-bench", b/"libvera.so.0", RIG]) for v, b in builds.items()}
    presets = ("native", "quality", "performance") if args.ray_study else ("balanced", "performance")
    cases = [(preset, v) for preset in presets for v in builds]
    if args.mode == "capture":
        args.raw.mkdir(parents=True, exist_ok=True)
        logs = args.out / "captures"
        logs.mkdir(parents=True, exist_ok=True)
        for preset, v in (cases if args.ray_study else [("native", "old"), *cases]):
            args.build, args.identity = builds[v], ids[v]
            name = "native" if preset == "native" and not args.ray_study else f"{v}-{preset}"
            run(args, preset, "travel", logs / name, args.raw / (name+".rgba"), denoise=denoise(v))
        if args.ray_study:
            frames, args.frames = args.frames, 64
            args.build, args.identity = builds["old"], ids["old"]
            for index, pose in (*reference_poses(frames), *reference_poses(frames, previous=True)):
                name = f"reference-{index}"
                run(args, "native", "still", logs / name, args.raw / (name+".rgba"), pose=pose)
            for v in ("old", "new"):
                args.build, args.identity = builds[v], ids[v]
                name = f"static-{v}-performance"
                run(args, "performance", "still", logs / name, args.raw / (name+".rgba"),
                    denoise=denoise(v), pose=POSES["street"])
        return

    logs = args.out / "raw"
    logs.mkdir(parents=True, exist_ok=True)
    groups = {key: [] for key in cases}
    rows = []
    for i in range(args.pairs):
        for order, (preset, v) in enumerate(cases[::-1] if i % 2 else cases):
            args.build, args.identity = builds[v], ids[v]
            trial = run(args, preset, "travel", logs / f"{v}-{preset}-{i}", denoise=denoise(v))
            groups[preset, v].append(trial)
            data = summarize("travel", preset, [trial])
            rows.append(dict(pair=i, order=order, version=v, **data))
            table(args.out / "runs.csv", rows)
            print(f"  {data['wall_fps']} FPS   KRU {data['median_reconstruction_ms']:.3f} ms", flush=True)
    table(args.out / "summary.csv", [dict(version=v, **summarize("travel", preset, trials))
                                     for (preset, v), trials in groups.items()])


if __name__ == "__main__":
    main()
