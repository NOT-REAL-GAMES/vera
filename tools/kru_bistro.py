#!/usr/bin/env python3
"""Run from the Vera root. Use 'perf' for clean timings and 'capture' for matched media.

The travel camera renders at a fixed time step of 1/120 s. Every other frame is
read back in a separate run and encoded at 60 Hz. The cafe uses a stationary
camera. Its PNG is the first frame after the same warmup as the timings.
"""
import argparse
import csv
import math
import os
from pathlib import Path
import re
import shlex
import shutil
import statistics
import subprocess
import tempfile

from night_trials import ARGS, POSES, RIG, SCENE, SETTINGS, digest

W, H = 3440, 1440
# Order is also the two-by-two comparison layout. Performance's 33 selects 1/3.
PRESETS = {"native": (4, 100, "Native AA", "3440 × 1440"),
           "quality": (3, 75, "Quality", "2580 × 1080"),
           "balanced": (2, 50, "Balanced", "1720 × 720"),
           "performance": (1, 33, "Performance", "1147 × 480")}
VIEWS = {"cafe": POSES["corner"], "travel": POSES["travel"]}
# Unscaled detail panels. The headers are outside the captured image.
CW, CH, BAR = 960, 540, 56
CROPS = {"cafe": (1936, 266), "travel": (1840, 274)}


def table(path, rows):
    with path.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=rows[0])
        writer.writeheader()
        writer.writerows(rows)


def run(args, preset, view, stem, raw=None, *, denoise=None, pose=None):
    temporal, scale, _, _ = PRESETS[preset]
    settings = ARGS.split()
    settings[settings.index("--scale")+1] = str(scale)
    settings[settings.index("--temporal")+1] = str(temporal)
    frames = 1 if raw and view == "cafe" and args.mode == "capture" else args.frames
    if denoise is not None:
        settings.append("--denoise" if denoise else "--no-denoise")
    cmd = [args.build / "vera-bench", "--scene", args.scene, "--lights", RIG, *settings,
           "--warmup", args.warmup, "--frames", frames, *(pose or VIEWS[view]).split()]
    cmd += (["--video-raw", raw, "--video-stride", 2] if raw else ["--csv", stem.with_suffix(".csv")])
    cmd = list(map(str, cmd))
    env = dict(os.environ, LC_ALL="C", VERA_TRACE_PROFILE="1",
               LD_LIBRARY_PATH=str(args.build.resolve()) + os.pathsep + os.getenv("LD_LIBRARY_PATH", ""))
    env.pop("VERA_COMPACT_NIGHT_BLAS", None)
    log = stem.with_suffix(".log")
    print(stem.name, flush=True)
    with log.open("w") as stream:
        print(args.identity, shlex.join(cmd), sep="\n", file=stream, flush=True)
        ret = subprocess.run(cmd, env=env, stdout=stream, stderr=subprocess.STDOUT)
    text = log.read_text()
    if ret.returncode:
        raise RuntimeError(f"{log}\n{text[-1500:]}")
    header = next(line for line in text.splitlines() if " 3440x1440 " in line)
    required = set(SETTINGS.split()) - {"scale=100", "temporal=4"}
    if denoise is not None:
        required.add(f"denoise={int(denoise)}")
    required.update({f"scale={scale}", f"temporal={temporal}", f"frames={frames}", f"warmup={args.warmup}"})
    if required - set(header.split()):
        raise ValueError(f"Unexpected renderer settings in {log}: {header}")
    if "RTX 4080" in header and any(tag not in text for tag in
                                       ("Vera night profile: shuffle + meshlet hits", "Vera compact KHR ")):
        raise ValueError(f"Missing optimized night profile or BLAS compaction in {log}")
    if raw:
        if raw.stat().st_size != ((frames+1)//2) * W*H*4:
            raise ValueError(f"Partial capture in {log}")
        return
    with stem.with_suffix(".csv").open() as stream:
        rows = list(csv.DictReader(stream))
    if len(rows) != frames:
        raise ValueError(f"Partial measurement in {log}")
    for i, row in enumerate(rows):
        if not (row["work"] == "world" and int(row["frame"]) == i and row["mask"] == "15"
                and all(float(row[k]) == 1 for k in ("shadow", "reflection", "ao", "gi"))
                and row["missing"] == row["upload_failures"] == "0" and row["revision"] == "1"
                and int(row["as_bytes"]) > 0 and int(row["bytes_read"]) > 0
                and all(0 < float(row[k]) < math.inf for k in ("interval_ms", "gpu_ms", "reconstruction_ms"))):
            raise ValueError(f"Check RT, residency and timestamps in {log}, frame {i}")
    # vera-bench prints one decimal place for host-wall throughput.
    return rows, float(re.search(r"\bfps=([0-9.]+)", text)[1])


def summarize(view, preset, batches):
    rows = [r for batch, _ in batches for r in batch]
    dt = sorted(float(r["interval_ms"]) for r in rows)
    n = len(dt)
    within = sum(x <= 5 for x in dt)
    out = dict(view=view, preset=preset, frames=n, wall_fps=round(n/sum(len(r)/f for r, f in batches), 1),
               completion_fps=round(1000/statistics.mean(dt), 3), p99_ms=dt[math.ceil(.99*n)-1],
               le5_frames=within, le5_pct=round(100*within/n, 3))
    for key in ("cpu_ms", "gpu_ms", "reconstruction_ms", "lighting_ms", "visibility_ms"):
        values = [float(r[key]) for r in rows]
        out["mean_"+key] = round(statistics.mean(values), 6)
        out["median_"+key] = round(statistics.median(values), 6)
    return out


def measure(args):
    raw = args.out / "raw"
    raw.mkdir(exist_ok=True)
    groups = {(view, p): [] for view in args.views for p in PRESETS}
    runs = []
    for pair in range(args.pairs):
        # Reverse the order on alternate passes. Only compare the same camera.
        step = -1 if pair % 2 else 1
        for view in args.views:
            for order, p in enumerate(list(PRESETS)[::step]):
                sample = run(args, p, view, raw / f"{view}-{p}-{pair}")
                groups[view, p].append(sample)
                runs.append(dict(pair=pair, order=order, **summarize(view, p, [sample])))
                table(args.out / "runs.csv", runs)
                print(f"  {runs[-1]['wall_fps']} FPS   p99 {runs[-1]['p99_ms']:.3f} ms", flush=True)
    summary = [summarize(view, preset, batches) for (view, preset), batches in groups.items()]
    native = {r["view"]: r["mean_gpu_ms"] for r in summary if r["preset"] == "native"}
    for r in summary:
        r["gpu_saved_vs_native_aa_ms"] = round(native[r["view"]] - r["mean_gpu_ms"], 6)
    table(args.out / "summary.csv", summary)


def template():
    from PIL import Image, ImageDraw, ImageFont
    out = Image.new("RGBA", (2*CW, 2*(CH+BAR)))
    draw = ImageDraw.Draw(out)
    try:
        title = ImageFont.truetype("Lato-Bold.ttf", 25)
        body = ImageFont.truetype("Lato-Regular.ttf", 22)
    except OSError:
        title = body = ImageFont.load_default(size=22)
    for i, (_, _, label, size) in enumerate(PRESETS.values()):
        x, y = (i % 2)*CW, (i // 2)*(CH+BAR)
        draw.rectangle((x, y, x+CW-1, y+BAR-1), "#10171e")
        draw.rectangle((x+20, y+15, x+23, y+40), "#e3ae77")
        draw.text((x+38, y+BAR//2), label, fill="#f8f6f0", font=title, anchor="lm")
        draw.text((x+CW-22, y+BAR//2), size + "   /   1:1 crop", fill="#aec1ce", font=body, anchor="rm")
    return out


def detail(view, frames):
    from PIL import Image
    x, y = CROPS[view]
    out = template()
    for i, frame in enumerate(frames):
        patch = frame[y:y+CH, x:x+CW, :3]
        out.paste(Image.fromarray(patch), ((i % 2)*CW, (i // 2)*(CH+BAR)+BAR))
    return out.convert("RGB")


def movie(out, work, files, arrays):
    if not shutil.which("ffmpeg"):
        # Preserve animation on installations without a video encoder.
        print("FFmpeg unavailable, writing the comparison as 15 FPS WebP", flush=True)
        frames = [detail("travel", group).resize((CW, CH+BAR))
                  for group in zip(*(a[::4] for a in arrays))]
        frames[0].save(out/"travel-detail.webp", save_all=True, append_images=frames[1:],
                       duration=67, loop=0, quality=90, method=2)
        return
    ffmpeg = ["ffmpeg", "-v", "error", "-nostdin", "-y"]
    cmd = [*ffmpeg, "-filter_complex_threads", "6"]
    rgba = ["-f", "rawvideo", "-pix_fmt", "rgba", "-s", f"{W}x{H}", "-framerate", "60", "-i"]
    encode = ["-c:v", "libx264", "-threads", "10", "-crf", "14", "-preset", "veryfast", "-pix_fmt", "yuv420p",
              "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709", "-movflags", "+faststart"]
    convert = "scale=out_color_matrix=bt709:out_range=tv,format=yuv420p"
    x, y = CROPS["travel"]
    overlay = work / "title.png"
    template().save(overlay)
    chunks = []
    placements = []
    for i, raw in enumerate(files):
        cmd += [*rgba, raw]
        chunks.append(f"[{i}:v]crop={CW}:{CH}:{x}:{y}[c{i}]")
        placements.append(f"{(i%2)*CW}_{(i//2)*(CH+BAR)+BAR}")
    cmd += ["-framerate", "60", "-i", overlay]
    chunks.append("[c0][c1][c2][c3]xstack=inputs=4:layout="+"|".join(placements)+":fill=black[p]")
    chunks.append(f"[p][4:v]overlay=0:0:format=rgb,{convert}[v]")
    subprocess.run([*cmd, "-filter_complex", ";".join(chunks), "-map", "[v]", *encode,
                    out / "travel-detail.mp4"], check=True)
    for preset, raw in zip(PRESETS, files):
        print(f"Encoding {preset}", flush=True)
        subprocess.run([*ffmpeg, *rgba, raw, "-vf", convert, *encode, out / f"travel-{preset}.mp4"], check=True)
    overview(out, work)


def overview(out, work):
    """Put the full field of view in each quadrant. Use the detail clip to judge 1:1 pixels."""
    from PIL import Image, ImageDraw, ImageFont
    labels = Image.new("RGBA", (W, H))
    draw = ImageDraw.Draw(labels)
    try:
        font = ImageFont.truetype("Lato-Bold.ttf", 28)
    except OSError:
        font = ImageFont.load_default(size=28)
    cmd = ["ffmpeg", "-v", "error", "-nostdin", "-y", "-filter_complex_threads", "6"]
    graph = []
    for i, (preset, (_, _, title, size)) in enumerate(PRESETS.items()):
        x, y = (i % 2)*W//2 + 22, (i // 2)*H//2 + 22
        caption = f"{title}   /   {size}"
        draw.rounded_rectangle((x, y, x+draw.textlength(caption, font=font)+40, y+54),
                               radius=8, fill="#10171eee")
        draw.text((x+20, y+27), caption, font=font, fill="#f8f6f0", anchor="lm")
        cmd += ["-threads", "3", "-i", out / f"travel-{preset}.mp4"]
        graph.append(f"[{i}:v]scale={W//2}:{H//2}:flags=lanczos[v{i}]")
    labels.save(work / "overview.png")
    cmd += ["-framerate", "60", "-i", work / "overview.png"]
    graph.append(f"[v0][v1][v2][v3]xstack=inputs=4:layout=0_0|{W//2}_0|0_{H//2}|{W//2}_{H//2}[grid]")
    graph.append("[grid][4:v]overlay=0:0[overview]")
    subprocess.run([*cmd, "-filter_complex", ";".join(graph), "-map", "[overview]", "-c:v", "libx264",
                    "-threads", "10", "-crf", "15", "-preset", "veryfast", "-pix_fmt", "yuv420p",
                    "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709",
                    "-movflags", "+faststart", out / "travel-overview.mp4"], check=True)


def differences(view, arrays):
    """RGB8 differences on precisely the pixels shown in the comparison, before encoding."""
    import numpy as np
    x, y = CROPS[view]
    result = []
    ref = arrays[0][:, y:y+CH, x:x+CW, :3]
    for preset, seq in zip(list(PRESETS)[1:], arrays[1:]):
        absolute = squared = delta = 0.
        prev = None
        for a, b in zip(ref, seq[:, y:y+CH, x:x+CW, :3]):
            diff = np.subtract(a, b, dtype=np.float32)
            absolute += np.sum(np.abs(diff), dtype=np.float64)
            squared += np.sum(diff*diff, dtype=np.float64)
            if prev is not None:
                # Difference of signed temporal changes between two displayed frames.
                delta += np.sum(np.abs(diff-prev), dtype=np.float64)
            prev = diff
        result.append(dict(view=view, preset=preset, reference="native", frames=len(ref),
                           x=x, y=y, width=CW, height=CH, mae=absolute/ref.size,
                           rms=math.sqrt(squared/ref.size),
                           temporal_mae=delta/(ref.size-ref[0].size) if len(ref)>1 else ""))
    return result


def capture(args):
    import numpy as np
    from PIL import Image
    logs = args.out / "captures"
    logs.mkdir(exist_ok=True)
    for view in args.views:
        count = (args.frames+1)//2 if view == "travel" else 1
        size = len(PRESETS)*W*H*4*count
        if shutil.disk_usage(args.scratch).free < size:
            raise RuntimeError(f"{args.scratch} needs {size/(1024**3):.1f} GiB free for {view}")
        with tempfile.TemporaryDirectory(dir=args.scratch, prefix="kru-") as work:
            work = Path(work)
            files = [work / f"{p}.rgba" for p in PRESETS]
            arrays = []
            for p, raw in zip(PRESETS, files):
                run(args, p, view, logs / f"{view}-{p}", raw)
                array = np.memmap(raw, dtype=np.uint8, mode="r", shape=(count, H, W, 4))
                arrays.append(array)
                Image.fromarray(array[count//2, :, :, :3]).save(args.out / f"{view}-{p}.png", compress_level=3)
            detail(view, [a[count//2] for a in arrays]).save(args.out / f"{view}-detail.png")
            table(args.out / f"{view}-detail.csv", differences(view, arrays))
            if view == "travel":
                movie(args.out, work, files, arrays)
            del array, arrays


def stability(args):
    """Measure temporal fluctuations with motion, exposure and the lighting rig held fixed."""
    import numpy as np
    logs = args.out / "stationary"
    logs.mkdir(exist_ok=True)
    count = (args.frames+1)//2
    x, y = CROPS["cafe"]
    results = []
    with tempfile.TemporaryDirectory(dir=args.scratch, prefix="kru-still-") as work:
        raw = Path(work) / "still.rgba"
        for preset in PRESETS:
            run(args, preset, "cafe", logs / preset, raw)
            a = np.memmap(raw, dtype=np.uint8, mode="r", shape=(count, H, W, 4))
            crop = a[:, y:y+CH, x:x+CW, :3].astype(np.float32)
            luma = crop @ np.array([.2126, .7152, .0722], dtype=np.float32)
            variation = luma.std(axis=0)
            results.append(dict(preset=preset, frames=count, x=x, y=y, width=CW, height=CH,
                                mean_luma=luma.mean(), mean_sigma=variation.mean(),
                                rms_sigma=np.sqrt(np.mean(variation**2)),
                                p95_sigma=np.percentile(variation, 95), p99_sigma=np.percentile(variation, 99)))
            del a, crop, luma, variation
    table(args.out / "stationary.csv", results)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("mode", choices=("perf", "capture", "stability"))
    p.add_argument("--out", type=Path, default=Path("results/night/kru"))
    p.add_argument("--build", type=Path, default=Path("build"))
    p.add_argument("--scene", type=Path, default=SCENE)
    p.add_argument("--views", choices=VIEWS, nargs="+", default=list(VIEWS))
    p.add_argument("--warmup", type=int, default=120)
    p.add_argument("--frames", type=int)
    p.add_argument("--pairs", type=int, default=2, help="timing passes in alternating order")
    p.add_argument("--scratch", type=Path, default=Path("/tmp"))
    args = p.parse_args()
    if args.frames is None:
        args.frames = 64 if args.mode == "stability" else 600
    if args.mode == "stability" and (args.frames < 3 or args.frames > 256):
        p.error("Use 3 to 256 stationary frames")
    if args.pairs < 1 or args.frames < 2 or args.warmup < 1 or len(set(args.views)) != len(args.views):
        p.error("Use positive --pairs and --warmup, --frames >=2 and distinct views")
    args.out.mkdir(parents=True, exist_ok=True)
    paths = [args.build/"vera-bench", args.build/"libvera.so.0", args.scene, RIG]
    args.identity = "sha256 " + " ".join(f"{path.name}={digest(path)}" for path in paths)
    {"perf": measure, "capture": capture, "stability": stability}[args.mode](args)


if __name__ == "__main__":
    main()
