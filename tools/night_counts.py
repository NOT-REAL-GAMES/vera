#!/usr/bin/env python3
"""Collect per-frame query counts separately from timing (instrumented builds only)."""
import argparse
import csv
import os
from pathlib import Path
import subprocess
from night_trials import ARGS, POSES, RIG, ROOT, SCENE

SLOTS = ["reflections", "diffuse_ao", "directional", "bounce", "gi_validation", "saved_reflections",
         "saved_diffuse", "saved_directional", "saved_bounce", "rejected_gi", "accepted_gi", "direct",
         "blocked_di_history", "candidates", "alpha_rejects"]
def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("variants", nargs="+")
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--views", nargs="+", choices=list(POSES), default=list(POSES))
    p.add_argument("--warmup", type=int, default=24)
    p.add_argument("--frames", type=int, default=8)
    args = p.parse_args()
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with args.out.open("w") as stream:
        writer = csv.writer(stream)
        writer.writerow(["variant","view","frame",*SLOTS])
        for variant in args.variants:
            lib = (ROOT / variant).resolve()
            for view in args.views:
                result = subprocess.run([lib / "vera-bench","--scene", SCENE, "--lights", RIG, *ARGS.split(),
                                         "--warmup",str(args.warmup),"--frames",str(args.frames),*POSES[view].split()],
                                        env=dict(os.environ,LD_LIBRARY_PATH=str(lib)+":"+os.getenv("LD_LIBRARY_PATH","")),
                                        capture_output=True,text=True,check=True)
                counts = sorted([list(map(int,line.split(",")[1:])) for line in result.stderr.splitlines()
                                 if line.startswith("vera-rays,")])
                if [v[0] for v in counts] != list(range(args.warmup+args.frames)):
                    raise ValueError(f"{variant}: missing counters, build with +counters")
                for i, *v in counts[args.warmup:]:
                    if len(v)!=len(SLOTS) or v[0]+v[5]!=v[1]+v[6] or v[14]>v[13]:
                        raise ValueError(f"{variant}: inconsistent ray accounting")
                    writer.writerow([variant,view,i,*v])
                stream.flush()
                print(variant,view,counts[-1],flush=True)
if __name__ == "__main__":
    main()
