#!/usr/bin/env python3
"""Evaluate uncompressed captures from kru_motion_trials.py capture --ray-study."""
import argparse
from pathlib import Path

import numpy as np

from kru_bistro import H, W, table
from kru_motion_trials import reference_poses


def stream(path, count):
    if path.stat().st_size != count*H*W*4:
        raise ValueError(f"Expected {count} 3440x1440 RGBA8 frames in {path}")
    return np.memmap(path, mode="r", dtype=np.uint8, shape=(count, H, W, 4))[..., :3]


def measure_noise(frames):
    # Population standard deviation per pixel on the display grid, then
    # average over the entire screen. Include quiet pixels and silhouettes.
    mean = np.zeros((H, W), np.float64)
    squares = np.zeros_like(mean)
    for frame in frames:
        r, g, b = np.moveaxis(frame.astype(np.float32), -1, 0)
        y = .2126*r + .7152*g + .0722*b
        mean += y
        squares += y*y
    mean /= len(frames)
    variation = np.sqrt(np.maximum(0, squares/len(frames)-mean*mean))
    return dict(frames=len(frames), mean_luma=mean.mean(), mean_temporal_std=variation.mean(),
                std_over_4_pct=100*np.mean(variation>4))


def measure_detail(image, reference, edges):
    error = np.abs(np.subtract(image, reference, dtype=np.float32))
    # Count both endpoints of each strong reference edge, per channel.
    total = ((error[1:]+error[:-1])*edges[0]).sum(dtype=np.float64)
    total += ((error[:, 1:]+error[:, :-1])*edges[1]).sum(dtype=np.float64)
    count = sum(np.count_nonzero(mask) for mask in edges)
    return dict(mae=error.mean(dtype=np.float64), rms=np.sqrt((error*error).mean(dtype=np.float64)),
                edge_mae=total/(2*count) if count else None, error_over_24_pct=100*np.mean(error>24))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--raw", type=Path, required=True)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--frames", type=int, default=300, help="Number of frames per moving capture")
    args = p.parse_args()
    if args.frames < 4:
        p.error("Expected at least four frames")
    args.out.mkdir(parents=True, exist_ok=True)
    static = []
    for v in ("old", "new"):
        frames = stream(args.raw / f"static-{v}-performance.rgba", 32)
        static.append(dict(preset="performance", version=v, **measure_noise(frames)))
    table(args.out / "static.csv", static)

    rows = []
    for index, _ in reference_poses(args.frames*2):
        # A converged, held view of that pose avoids using an old or new
        # moving sequence as ground truth. Average RGB8 before computing edges.
        fixed = stream(args.raw / f"reference-{index}.rgba", 32)
        ref = fixed.mean(axis=0, dtype=np.float32)
        # Use independent stationary references at adjacent positions to
        # measure how closely the moving image follows the camera change.
        previous = stream(args.raw / f"reference-{index-1}.rgba", 32)
        change = ref - previous.mean(axis=0, dtype=np.float32)
        edges = [np.abs(np.diff(ref, axis=axis)) > 15 for axis in (0, 1)]
        for preset in ("native", "quality", "performance"):
            for v in ("old", "kru", "new"):
                moving = stream(args.raw / f"{v}-{preset}.rgba", args.frames)
                data = measure_detail(moving[index], ref, edges)
                delta = np.subtract(moving[index], moving[index-1], dtype=np.float32)
                data["temporal_mae"] = np.abs(delta-change).mean(dtype=np.float64)
                rows.append(dict(preset=preset, version=v, frame=index, **data))
    table(args.out / "detail.csv", rows)


if __name__ == "__main__":
    main()
