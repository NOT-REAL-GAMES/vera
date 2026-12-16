"""Check full-rate native runs and recount the 200 FPS deadline from raw intervals."""
import csv
import re
import statistics
import struct
import sys
from pathlib import Path

root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).parent
writer = csv.writer(sys.stdout, lineterminator="\n")
writer.writerow(["view", "path", "fps", "gain_percent", "gpu_median_ms", "lighting_median_ms", "p99_ms",
                 "frames_le_5ms", "frames_le_8.33ms", "frames", "vram_bytes"])
for view in ("corner", "street", "canopy", "travel"):
    for mode in ("reference", "rt"):
        stem = root / f"{view}-{mode}"
        with stem.with_suffix(".csv").open() as file:
            frames = list(csv.DictReader(file))
        assert len(frames) == 1000, stem
        with stem.with_suffix(".png").open("rb") as file:
            assert struct.unpack(">II", file.read(24)[16:24]) == (3440, 1440), stem
        log = stem.with_suffix(".log").read_text()
        assert "3440x1440 frames=1000 warmup=240 pipeline=deferred scale=100 temporal=4 jitter=1" in log
        fps = float(re.search(r"fps=([.\d]+)", log)[1])
        if mode == "reference":
            baseline = fps
            baseline_bytes = int(frames[0]["vram"])
        else:
            assert baseline_bytes - int(frames[0]["vram"]) == 2832120 * 32, "Expected packed Bistro records"
        for i, row in enumerate(frames):
            assert row["mask"] == "15" and int(row["frame"]) == i, stem
            assert row["revision"] == "1" and int(row["bytes_read"]) == 1152313416, stem
            assert row["missing"] == row["upload_failures"] == "0" and int(row["as_bytes"]) > 0, stem
            assert row["vram"] == frames[0]["vram"]
            assert all(float(row[k]) == 1 for k in ("shadow", "reflection", "ao", "gi")), stem
        intervals = sorted(float(row["interval_ms"]) for row in frames)
        assert abs(intervals[989] - float(re.search(r"p99=([.\d]+)", log)[1])) < 0.0001
        gpu, light = [statistics.median(float(row[k]) for row in frames) for k in ("gpu_ms", "lighting_ms")]
        writer.writerow([view, mode, fps, round(100 * (fps / baseline - 1), 1), round(gpu, 3), round(light, 3),
                         round(intervals[989], 3), sum(x <= 5 for x in intervals),
                         sum(x <= 1000 / 120 for x in intervals), len(frames), frames[0]["vram"]])
