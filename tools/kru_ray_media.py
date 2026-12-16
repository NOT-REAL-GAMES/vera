#!/usr/bin/env python3
"""Make synchronized KRU motion comparisons from six 3440 × 1440 RGBA8 captures.

Supply {old,new}-{native,quality,performance}.rgba from the same 60 Hz replay.
The MP4s show the entire sequence. PNGs use the uncompressed middle frame.
"""
import argparse
from pathlib import Path
import subprocess

import numpy as np
from PIL import Image, ImageDraw, ImageFont

from kru_bistro import BAR, CH, CROPS, CW, H, PRESETS, W
from kru_motion_review import encode, read_crop


def compare(args, name, presets, static=False):
    print(f"Encoding {name} comparison", flush=True)
    panels = [(preset, version) for preset in presets for version in ("old", "new")]
    sheet = Image.new("RGB", (2*CW, len(presets)*(CH+BAR)), "#10171e")
    draw = ImageDraw.Draw(sheet)
    try:
        title = ImageFont.truetype("Lato-Bold.ttf", 25)
        body = ImageFont.truetype("Lato-Regular.ttf", 21)
    except OSError:
        title = ImageFont.load_default(size=25)
        body = ImageFont.load_default(size=21)
    tiles = []
    for i, (preset, version) in enumerate(panels):
        x, y = (i%2)*CW, (i//2)*(CH+BAR)
        label, source_size = PRESETS[preset][2:]
        tag, accent = ("Before", "#eaba8c") if version == "old" else ("After", "#79dbca")
        if static:
            label += "   /   " + ("Bookshop" if i<2 else "Bakery")
        draw.rounded_rectangle((x+16, y+10, x+116, y+BAR-10), radius=6, fill=accent)
        draw.text((x+66, y+BAR//2), tag, font=title, fill="#10171e", anchor="mm")
        draw.text((x+130, y+BAR//2), label, font=title, fill="#f8f6f0", anchor="lm")
        draw.text((x+CW-20, y+BAR//2), source_size+"   /   1:1 crop", font=body,
                  fill="#aec1ce", anchor="rm")
        prefix = "static-" if static else ""
        crop = ((190, 105) if i<2 else (925, 475)) if static else CROPS["travel"]
        tiles.append((args.raw / f"{prefix}{version}-{preset}.rgba", x, y+BAR, (*crop, CW, CH)))

    rgb = np.array(sheet)
    count = 32 if static else args.frames
    with encode(args.out / f"{name}.mp4", rgb) as movie:
        for frame in range(count):
            for path, x, y, crop in tiles:
                rgb[y:y+CH, x:x+CW] = read_crop(path, frame, crop)
            if frame == count//2:
                Image.fromarray(rgb).save(args.out / f"{name}.png", compress_level=3)
            for _ in range(4 if static else 1):
                movie.stdin.write(rgb)
    if movie.returncode:
        raise subprocess.CalledProcessError(movie.returncode, movie.args)


def full_frame(args, name):
    print(f"Encoding {name} at {W} × {H}", flush=True)
    path = args.raw / f"{name}.rgba"
    still = read_crop(path, args.frames//2, (0, 0, W, H))
    Image.fromarray(still).save(args.out / f"{name}.png", compress_level=3)
    # Feed the large raw streams straight to FFmpeg, skipping Python frame copies.
    subprocess.run([
        "ffmpeg", "-v", "error", "-nostdin", "-y", "-f", "rawvideo", "-pix_fmt", "rgba",
        "-s", f"{W}x{H}", "-framerate", "60", "-i", path, "-vf",
        "scale=out_color_matrix=bt709:out_range=tv,format=yuv420p",
        "-c:v", "libx264", "-threads", "10", "-crf", "13", "-preset", "veryfast",
        "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709",
        "-movflags", "+faststart", args.out / f"{name}.mp4"], check=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--raw", type=Path, required=True)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--frames", type=int, default=300, help="Expected frames per capture")
    p.add_argument("--noise-only", action="store_true", help="Compare 32 stationary Performance samples at 15 Hz")
    args = p.parse_args()
    if args.frames < 1:
        p.error("Expected at least one frame")
    if args.noise_only:
        args.out.mkdir(parents=True, exist_ok=True)
        compare(args, "noise", ("performance", "performance"), static=True)
        return
    for preset in ("native", "quality", "performance"):
        for version in ("old", "new"):
            path = args.raw / f"{version}-{preset}.rgba"
            if not path.is_file() or path.stat().st_size != args.frames*W*H*4:
                p.error(f"Expected {args.frames} RGBA8 frames at {W}x{H} in {path}")
    args.out.mkdir(parents=True, exist_ok=True)
    compare(args, "motion", ("native", "quality"))
    compare(args, "performance", ("performance",))
    for name in ("new-native", "new-quality"):
        full_frame(args, name)


if __name__ == "__main__":
    main()
