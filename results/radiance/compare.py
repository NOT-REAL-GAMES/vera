"""Check full-rate samples and compare native Bistro captures. Run from the repository root."""
import csv
import re
from pathlib import Path

import numpy as np
from PIL import Image

here = Path(__file__).resolve().parent
before = here.parent / "bistro"


def image(folder, view, mode):
    with Image.open(folder / f"{view}-{mode}.png") as picture:
        assert picture.size == (3440, 1440)
        return np.asarray(picture.convert("RGB"), dtype=np.int16)


def measurements(folder, view, mode):
    stem = folder / f"{view}-{mode}"
    with stem.with_suffix(".csv").open() as f:
        frames = list(csv.DictReader(f))
    assert len(frames) == 1000
    for i, frame in enumerate(frames):
        assert int(frame["frame"]) == i
        assert int(frame["revision"]) == 1 and int(frame["bytes_read"]) == 1152313416
        assert int(frame["missing"]) == int(frame["upload_failures"]) == 0
        assert int(frame["mask"]) == (0 if mode == "raster" else 15)
        assert (int(frame["as_bytes"]) > 0) == (mode != "raster")
        for k in ("shadow", "reflection", "ao", "gi"):
            if mode == "rt":
                assert float(frame[k]) == 1
            elif mode == "adaptive":
                assert 0 < float(frame[k]) <= 1
    log = stem.with_suffix(".log").read_text()
    assert "3440x1440 frames=1000 warmup=240 pipeline=deferred scale=100 temporal=4 jitter=1" in log
    fps = float(re.search(r"fps=([.\d]+)", log)[1])
    intervals = sorted(float(f["interval_ms"]) for f in frames)
    deadline = 1000 / {"raster": 240, "rt": 200, "adaptive": 120}[mode]
    return fps, intervals[989], sum(t <= deadline for t in intervals) / 10


print("view,mode,fps_before,fps_after,gain_percent,p99_ms,on_time_percent,mae_before,mae_after,bias_before,bias_after")
for view in ("corner", "street", "canopy", "travel"):
    reference = image(before, view, "rt")
    for mode in ("raster", "adaptive", "rt"):
        baseline, _, _ = measurements(before, view, mode)
        fps, p99, on_time = measurements(here, view, mode)
        old = image(before, view, mode) - reference
        new = image(here, view, mode) - reference
        print(f"{view},{mode},{baseline},{fps},{100*(fps/baseline-1):.1f},{p99:.3f},{on_time:.1f},"
              f"{np.abs(old).mean():.3f},{np.abs(new).mean():.3f},{old.mean():.3f},{new.mean():.3f}", flush=True)
