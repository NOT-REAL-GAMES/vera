"""Compare native final frames to the archived primary-lighting build.

Run from the Vera root. The old rig, camera, scene, driver and frame indices
must agree. GPU timing comparisons use the independent two-run summaries.
"""
import csv
import re
from pathlib import Path
import sys

import numpy as np
from PIL import Image

old = Path("results/night/gi")
new = Path(sys.argv[1] if len(sys.argv) > 1 else "results/night/bounce")


def settings(stem):
    log = stem.with_suffix(".log").read_text().splitlines()
    rig = re.sub("libvera_sha256=[0-9a-f]+", "", log[4])
    return log[0], log[2], log[3], rig


def frames(view, mode):
    stem = f"{view}-{mode}"
    if settings(old / stem) != settings(new / stem):
        raise ValueError(f"Different settings for {stem}")
    for folder in (old, new):
        with Image.open(folder / f"{stem}.png") as image:
            if image.size != (3440, 1440) or image.mode != "RGB":
                raise ValueError(f"Expected native RGB8 in {folder / stem}")
            yield np.asarray(image, dtype=np.int16)


def row(view, mode, a, b):
    d = b - a
    peak = np.max(np.abs(d), axis=2)
    return [view, mode, *np.round(d.mean(axis=(0, 1)), 5), round(np.abs(d).mean(), 5),
            round(100 * (peak > 2).mean(), 4), round(100 * (peak > 8).mean(), 4)]


writer = csv.writer(sys.stdout, lineterminator="\n")
writer.writerow(["view", "comparison", "signed_red", "signed_green", "signed_blue",
                 "mae_rgb8", "any_gt2_pct", "any_gt8_pct"])
for view in ("corner", "street", "canopy", "travel"):
    prev, di = frames(view, "di")
    prev_gi, fast = frames(view, "fast")
    writer.writerow(row(view, "add_bounce_di", prev, di))
    writer.writerow(row(view, "add_bounce_fast", prev_gi, fast))
    writer.writerow(row(view, "add_fast_gi", di, fast))
