#!/usr/bin/env python3
"""Compare synchronized KRU before/after captures against Native AA.

Supply native.rgba plus {old,new}-{balanced,performance}.rgba, each an
uncompressed 3440 × 1440 RGBA8 stream from the same vera-bench replay.
Metrics use the exact crop shown, before compression. Temporal and gradient
MAE compare signed RGB changes to Native AA, over time and space respectively.
Edge MAE scores both endpoints of adjacent samples where the reference
changes by more than 15 code values in the channel being evaluated.
"""
import argparse
from contextlib import nullcontext
import math
from pathlib import Path
import subprocess

import numpy as np

from kru_bistro import BAR, CH, CROPS, CW, H, PRESETS, W, table

PANELS = [(preset, version) for preset in ("balanced", "performance") for version in ("old", "new")]


def read_crop(path, index, rect):
    # Map only the scanlines needed for this frame. Copy out tightly packed RGB
    # so none of the five multi-gigabyte input mappings need to remain live.
    x, y, width, height = rect
    lines = np.memmap(path, mode="r", dtype=np.uint8, offset=(index*H+y)*W*4, shape=(height, W, 4))
    return np.ascontiguousarray(lines[:, x:x+width, :3])


class Error:
    def __init__(self):
        self.absolute = self.square = self.temporal = self.gradient = 0
        self.edge_error = self.edge_pairs = self.jumps = 0
        self.prev = None

    def add(self, rgb, native, edges):
        # Taking the signed difference of residuals is equivalent to comparing
        # the two sequences' signed differences. All sums cover each RGB channel.
        d = np.subtract(rgb, native, dtype=np.float32)
        error = np.abs(d)
        self.absolute += error.sum(dtype=np.float64)
        self.square += (d*d).sum(dtype=np.float64)
        self.gradient += np.abs(d[1:]-d[:-1]).sum(dtype=np.float64)
        self.gradient += np.abs(d[:, 1:]-d[:, :-1]).sum(dtype=np.float64)
        self.edge_pairs += np.count_nonzero(edges[0]) + np.count_nonzero(edges[1])
        self.edge_error += ((error[1:]+error[:-1])*edges[0]).sum(dtype=np.float64)
        self.edge_error += ((error[:, 1:]+error[:, :-1])*edges[1]).sum(dtype=np.float64)
        if self.prev is not None:
            change = np.abs(d-self.prev)
            self.temporal += change.sum(dtype=np.float64)
            self.jumps += np.count_nonzero(change > 24)
        self.prev = d

    def row(self, preset, version, rect, frames):
        x, y, w, h = rect
        channels = 3*w*h
        pairs = 3*((w-1)*h + w*(h-1))
        return dict(preset=preset, version=version, reference="native", frames=frames,
                    x=x, y=y, width=w, height=h,
                    mae=self.absolute/(frames*channels), rms=math.sqrt(self.square/(frames*channels)),
                    temporal_mae=self.temporal/((frames-1)*channels),
                    jumps_pct=100*self.jumps/((frames-1)*channels),
                    edge_mae=self.edge_error/(2*self.edge_pairs) if self.edge_pairs else None,
                    gradient_mae=self.gradient/(frames*pairs))


def headers(width, height):
    from PIL import Image, ImageDraw, ImageFont
    sheet = Image.new("RGB", (2*width, 2*(height+BAR)), "#10171e")
    draw = ImageDraw.Draw(sheet)
    size = min(25, width//14)
    try:
        title = ImageFont.truetype("Lato-Bold.ttf", size)
        body = ImageFont.truetype("Lato-Regular.ttf", 21)
    except OSError:
        title = ImageFont.load_default(size=size)
        body = ImageFont.load_default(size=21)
    for i, (preset, version) in enumerate(PANELS):
        x, y = (i%2)*width, (i//2)*(height+BAR)
        label, source_size = PRESETS[preset][2:]
        tag, accent = ("Before", "#eaba8c") if version == "old" else ("After", "#79dbca")
        draw.rounded_rectangle((x+16, y+10, x+16+4*size, y+BAR-10), radius=6, fill=accent)
        draw.text((x+16+2*size, y+BAR//2), tag, font=title, fill="#10171e", anchor="mm")
        draw.text((x+30+4*size, y+BAR//2), label, font=title, fill="#f8f6f0", anchor="lm")
        if width >= 600:
            draw.text((x+width-20, y+BAR//2), source_size+"   /   1:1 crop",
                      font=body, fill="#aec1ce", anchor="rm")
    return np.array(sheet)


def encode(path, sheet):
    h, w = sheet.shape[:2]
    return subprocess.Popen([
        "ffmpeg", "-v", "error", "-nostdin", "-y", "-f", "rawvideo", "-pix_fmt", "rgb24",
        "-s", f"{w}x{h}", "-framerate", "60", "-i", "pipe:0", "-vf",
        "scale=out_color_matrix=bt709:out_range=tv,format=yuv420p",
        "-c:v", "libx264", "-threads", "8", "-crf", "13", "-preset", "veryfast",
        "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709",
        "-movflags", "+faststart", path], stdin=subprocess.PIPE)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--raw", type=Path, required=True)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--crop", type=int, nargs=4, metavar=("X", "Y", "WIDTH", "HEIGHT"),
                   default=(*CROPS["travel"], CW, CH))
    p.add_argument("--frames", type=int, default=300, help="Expected number of captured frames")
    p.add_argument("--metrics-only", action="store_true", help="Skip the MP4 and PNG")
    args = p.parse_args()
    x, y, w, h = args.crop
    if min(x, y) < 0 or min(w, h) < 2 or x+w > W or y+h > H or args.frames < 2:
        p.error("Choose a crop within the frame and at least two frames")
    if w < 224 and not args.metrics_only:
        p.error("Crops narrower than 224 pixels need --metrics-only to omit the headers")
    inputs = [args.raw / f"{v}-{p}.rgba" for p, v in PANELS]
    base = args.raw / "native.rgba"
    for path in [base, *inputs]:
        if not path.is_file() or path.stat().st_size != args.frames*W*H*4:
            p.error(f"Expected {args.frames} RGBA8 frames at {W}x{H} in {path}")

    args.out.mkdir(parents=True, exist_ok=True)
    totals = [Error() for _ in PANELS]
    if not args.metrics_only:
        from PIL import Image
        sheet = headers(w, h)
    with nullcontext() if args.metrics_only else encode(args.out / "motion.mp4", sheet) as movie:
        for index in range(args.frames):
            native = read_crop(base, index, args.crop).astype(np.int16)
            edges = [np.abs(np.diff(native, axis=axis)) > 15 for axis in (0, 1)]
            for i, path in enumerate(inputs):
                rgb = read_crop(path, index, args.crop)
                totals[i].add(rgb, native, edges)
                if movie:
                    left, top = (i%2)*w, (i//2)*(h+BAR)+BAR
                    sheet[top:top+h, left:left+w] = rgb
            if movie:
                if index == args.frames//2:
                    Image.fromarray(sheet).save(args.out / "motion.png", compress_level=3)
                movie.stdin.write(sheet)
    if movie and movie.returncode:
        raise subprocess.CalledProcessError(movie.returncode, movie.args)
    rows = [total.row(*panel, args.crop, args.frames) for panel, total in zip(PANELS, totals)]
    table(args.out / "motion.csv", rows)
    for r in rows:
        print(f"{r['preset']} {r['version']}   MAE {r['mae']:.4f}   "
              f"temporal {r['temporal_mae']:.4f}   gradient {r['gradient_mae']:.4f}")


if __name__ == "__main__":
    main()
