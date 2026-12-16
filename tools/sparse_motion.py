#!/usr/bin/env python3
"""Measure changing patches of color in matched vera-bench RGBA8 captures."""
import argparse
from pathlib import Path

import numpy as np


def tiles(path, width, height):
    count, remainder = divmod(path.stat().st_size, width * height * 4)
    if remainder or count < 2:
        raise ValueError(f"{path} needs at least two complete RGBA8 frames")
    frames = np.memmap(path, mode="r", dtype=np.uint8, shape=(count, height, width, 4))
    # Ignore incomplete edge tiles. Average before taking absolute values
    # so isolated speckles have less influence than coherent color changes.
    rows, cols = height // 8, width // 8
    means = np.empty((count, rows, cols, 3), np.float32)
    for out, frame in zip(means, frames):
        blocks = frame[:rows*8, :cols*8, :3].reshape(rows, 8, cols, 8, 3)
        out[:] = blocks.mean(axis=(1, 3), dtype=np.float32)
    return means


def report(path, delta):
    red, green, blue = np.moveaxis(delta, -1, 0)
    chroma = (np.abs(red - green) + np.abs(blue - green)) * .5
    luma = np.abs(.2126*red + .7152*green + .0722*blue)
    p99 = np.quantile(chroma, .99, method="inverted_cdf")
    print(f"{path}  chroma={chroma.mean():.4f}  chroma_p99={p99:.4f}  luma={luma.mean():.4f}")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("width", type=int)
    p.add_argument("height", type=int)
    p.add_argument("captures", type=Path, nargs="+")
    mode = p.add_mutually_exclusive_group(required=True)
    mode.add_argument("--period", type=int, help="compare revisits in a repeating yaw swing without dolly")
    mode.add_argument("--reference", type=Path, help="measure frame-to-frame change against a matching replay")
    args = p.parse_args()
    if min(args.width, args.height) < 8:
        p.error("need at least one 8 by 8 tile")
    ref = tiles(args.reference, args.width, args.height) if args.reference else None
    for path in args.captures:
        rgb = tiles(path, args.width, args.height)
        if ref is not None:
            if len(ref) != len(rgb):
                p.error(f"frame count mismatch for {path}")
            report(path, np.diff(rgb - ref, axis=0))
        else:
            period = args.period
            if not 1 <= period < len(rgb):
                p.error("period must be positive and shorter than the replay")
            report(path, rgb[period:] - rgb[:-period])


if __name__ == "__main__":
    main()
