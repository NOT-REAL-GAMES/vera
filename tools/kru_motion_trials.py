#!/usr/bin/env python3
"""Compare two Vera builds on identical nighttime Bistro camera motion, from the repo root."""
import argparse
from pathlib import Path

from kru_bistro import RIG, SCENE, digest, run, summarize, table


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("mode", choices=["perf", "capture"])
    p.add_argument("--before", type=Path, required=True, help="Directory with original vera-bench and libvera.so.0")
    p.add_argument("--after", type=Path, default=Path("build"))
    p.add_argument("--out", type=Path, default=Path("results/night/kru-motion"))
    p.add_argument("--raw", type=Path, help="Scratch directory for five raw capture streams (28 GiB)")
    p.add_argument("--pairs", type=int, default=2, help="Paired timing trials, reversing order each time")
    p.add_argument("--frames", type=int, default=600)
    p.add_argument("--warmup", type=int, default=120)
    args = p.parse_args()
    if args.frames < 3 or args.warmup < 0 or args.pairs < 1:
        p.error("Expected at least three frames, nonnegative warmup and at least one trial")
    if args.mode == "capture" and not args.raw:
        p.error("Specify --raw for capture")
    args.scene = SCENE
    builds = {"old": args.before, "new": args.after}
    ids = {v: "sha256 " + " ".join(f"{f.name}={digest(f)}" for f in
           [b/"vera-bench", b/"libvera.so.0", RIG]) for v, b in builds.items()}
    cases = [(preset, v) for preset in ("balanced", "performance") for v in builds]
    if args.mode == "capture":
        args.raw.mkdir(parents=True, exist_ok=True)
        logs = args.out / "captures"
        logs.mkdir(parents=True, exist_ok=True)
        for preset, v in [("native", "old"), *cases]:
            args.build, args.identity = builds[v], ids[v]
            name = "native" if preset == "native" else f"{v}-{preset}"
            run(args, preset, "travel", logs / name, args.raw / (name+".rgba"))
        return

    logs = args.out / "raw"
    logs.mkdir(parents=True, exist_ok=True)
    groups = {key: [] for key in cases}
    rows = []
    for i in range(args.pairs):
        for order, (preset, v) in enumerate(cases[::-1] if i % 2 else cases):
            args.build, args.identity = builds[v], ids[v]
            trial = run(args, preset, "travel", logs / f"{v}-{preset}-{i}")
            groups[preset, v].append(trial)
            data = summarize("travel", preset, [trial])
            rows.append(dict(pair=i, order=order, version=v, **data))
            table(args.out / "runs.csv", rows)
            print(f"  {data['wall_fps']} FPS   KRU {data['median_reconstruction_ms']:.3f} ms", flush=True)
    table(args.out / "summary.csv", [dict(version=v, **summarize("travel", preset, trials))
                                     for (preset, v), trials in groups.items()])


if __name__ == "__main__":
    main()
