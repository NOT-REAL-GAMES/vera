#!/usr/bin/env python3
"""Benchmark the Moana Island Scene. All generated assets stay in --out by default.

    python3 tools/island_bench.py --scene path/to/usd/island.usda --out build/island
    python3 tools/island_bench.py --scene build/island/scene.vera --modes sparse --gpu 1

Opening a USD stage times the first navigable frame and the remaining conversion.
All timed camera runs then reopen the portable cache. --video replays routes in
separate processes to keep readback and encoding out of performance results.
"""
import argparse
import csv
import json
import math
from pathlib import Path
import re
import shutil
import statistics
import subprocess

from PIL import Image, ImageChops, ImageDraw, ImageOps, ImageStat


CAMERAS = ("shotCam", "birdseyeCam", "beachCam", "dunesACam", "grassCam", "palmsCam", "rootsCam")
CUT_ORDER = ("birdseyeCam", "grassCam", "beachCam", "palmsCam", "rootsCam", "dunesACam", "shotCam")
ROUTES = ("flight", "cuts")
BUDGETS = {"normal": (8192, 4096), "constrained": (2048, 1024)}
TARGET_HZ = {"raster": 240, "rt": 120, "sparse": 60}
PASSES = ("gpu_ms", "cpu_ms", "setup_ms", "ray_build_ms", "visibility_ms", "lighting_ms",
          "glass_ms", "reconstruction_ms", "delivery_ms")


def resolution(mode):
    return (1280, 800) if mode == "sparse" else (3440, 1440)


def frame_count(mode, shot, quick):
    if quick:
        return {"flight": 120, "cuts": 56}.get(shot, 20)
    if shot in ROUTES:
        return TARGET_HZ[mode] * (60 if shot == "flight" else 14)
    return 300


def renderer(args, scene, mode, profile):
    width, height = resolution(mode)
    ram, vram = BUDGETS[profile]
    gpu = args.sparse_gpu if mode == "sparse" and args.sparse_gpu is not None else args.gpu
    cmd = [args.bench, "--scene", scene, "--gpu", gpu, "--width", width, "--height", height,
           "--ram-mib", ram, "--vram-mib", vram, "--warmup", 12 if args.quick else 120,
           "--settle-ms", 100 if args.quick else 2000]
    if mode == "sparse":
        cmd += ["--sparse-rt", "2x4", "--budget", "16.67", "--scale", 33, "--temporal", 1, "--jitter"]
    else:
        cmd += ["--rt", 15 if mode == "rt" else 0, "--fixed", "--scale", 100, "--temporal", 0]
    if args.validate:
        cmd += ["--validate"]
    return list(map(str, cmd))


def run(cmd, log):
    print(log.stem, flush=True)
    with log.open("w") as dest:
        dest.write(json.dumps(cmd) + "\n")
        dest.flush()
        result = subprocess.run(cmd, stdout=dest, stderr=subprocess.STDOUT)
    output = log.read_text(errors="replace")
    if result.returncode:
        raise RuntimeError(f"See {log}\n{output[-1500:]}")
    return output


def startup(output):
    line = next((s for s in output.splitlines() if s.startswith("startup ")), None)
    if not line:
        raise ValueError("No v3 startup telemetry in benchmark output")
    values = dict(s.split("=", 1) for s in line.split()[1:])
    return {k: float(v) if k.endswith("_ms") else v if k == "groups" else int(v)
            for k, v in values.items()}


def cut_metrics(rows):
    starts = [i for i, row in enumerate(rows) if int(row["camera_cut"])]
    if len(starts) != len(CUT_ORDER) or starts[0] != 0:
        raise ValueError("Missing a camera cut")
    cuts = {}
    for camera, start, end in zip(CUT_ORDER, starts, starts[1:] + [len(rows)]):
        segment = rows[start:end]
        # A transient zero on the first frame can precede a late stream request.
        # Measure the start of the final uninterrupted gap-free run.
        last_missing = max((i for i, r in enumerate(segment) if int(r["missing"])), default=-1)
        settled = None if last_missing == len(segment) - 1 else sum(
            float(r["interval_ms"]) for r in segment[:last_missing + 1])
        cuts[camera] = {"first_frame_ms": float(segment[0]["interval_ms"]),
                        "initial_missing": int(segment[0]["missing"]),
                        "final_missing": int(segment[-1]["missing"]),
                        "settled_ms": settled}
    return cuts


def summarize(rows, output, mode, profile, shot, frames):
    header = next((s for s in output.splitlines() if " driver=" in s and " frames=" in s), "")
    wall = re.search(r"^world indirect mask=\d+ run=1 fps=([\d.]+)", output, re.M)
    size = "%dx%d" % resolution(mode)
    if not wall or len(rows) != frames or size not in header.split() or "pipeline=streamed" not in header:
        raise ValueError(f"Unexpected run configuration or incomplete trace: {header}")
    expected = 0 if mode == "raster" else 15
    for i, row in enumerate(rows):
        if (int(row["frame"]) != i or int(row["mask"]) != expected or int(row["upload_failures"]) or
                not int(row["complete"]) or not int(row["total_groups"]) or
                row["completed_groups"] != row["total_groups"] or not int(row["active_instances"])):
            raise ValueError(f"Incomplete scene, upload failure or incorrect mask at frame {i}")
        rates = [float(row[key]) for key in ("shadow", "reflection", "ao", "gi")]
        if expected and (not int(row["as_bytes"]) or
                         not all(0 < x < 1 if mode == "sparse" else x == 1 for x in rates)):
            raise ValueError(f"Ray tracing missing or incorrect rate at frame {i}")
        if (not 0 < float(row["interval_ms"]) < math.inf or
                not all(0 <= float(row[k]) < math.inf for k in PASSES)):
            raise ValueError(f"Invalid timing at frame {i}")
    intervals = sorted(float(r["interval_ms"]) for r in rows)
    misses = sum(t > 1000 / TARGET_HZ[mode] for t in intervals)
    peaks = {key: max(int(r[key]) for r in rows) for key in
             ("ram", "vram", "as_bytes", "missing", "active_instances", "visible_meshlets",
              "resident_pages", "total_pages", "bytes_read", "physical_bytes_read", "evictions", "reloads")}
    ram, vram = BUDGETS[profile]
    result = {
        "mode": mode, "profile": profile, "shot": shot, "device": header.split(" driver=")[0],
        "configuration": header, "frames": frames, "wall_fps": float(wall[1]),
        "p50_ms": statistics.median(intervals), "p99_ms": intervals[math.ceil(.99 * frames) - 1],
        "misses": misses, "within_budget_pct": 100 * (frames - misses) / frames,
        "deadline_pass": 100 * misses <= frames, "scene_memory_pass": (
            peaks["ram"] <= ram << 20 and peaks["vram"] <= vram << 20),
        "startup": startup(output), "peak": peaks,
        "passes_p50": {key: statistics.median(float(r[key]) for r in rows) for key in PASSES},
        "mean_trace_fraction": {
            key: statistics.mean(float(r[key]) for r in rows) for key in ("shadow", "reflection", "ao", "gi")
        },
        "fallback_frames": sum(int(r["missing"]) > 0 for r in rows),
        "final_missing": int(rows[-1]["missing"]),
    }
    if shot == "cuts":
        result["cuts"] = cut_metrics(rows)
    return result


def compare(image, ref, path):
    # Vera holds the vertical lens fixed. Crop the wider source horizontally
    # for 16:10 rather than stretching the 2.39:1 reference.
    ref = ImageOps.fit(ref.convert("RGB"), image.size, method=Image.Resampling.LANCZOS)
    diff = ImageChops.difference(image, ref)
    diff.save(path)
    return {"mae_rgb_8bit": statistics.mean(ImageStat.Stat(diff).mean),
            "rmse_rgb_8bit": math.sqrt(statistics.mean(v ** 2 for v in ImageStat.Stat(diff).rms))}


def gallery(path, name, panels):
    # Leave center crops at one source pixel per output pixel.
    width = 640
    height = max(round(width * im.height / im.width) for _, im in panels)
    out = Image.new("RGB", (width * len(panels), height + 318), "#141719")
    draw = ImageDraw.Draw(out)
    for i, (label, im) in enumerate(panels):
        x = i * width
        draw.text((x + 12, 10), f"Moana Island Scene  /  {name}  /  {label}", fill="white")
        thumb = ImageOps.contain(im, (width, height), Image.Resampling.LANCZOS)
        out.paste(thumb, (x, 32 + (height - thumb.height) // 2))
        left, top = (im.width - width) // 2, (im.height - 272) // 2
        out.paste(im.crop((left, top, left + width, top + 272)), (x, height + 42))
    out.save(path)


def film(cmd, mode, shot, path, quick):
    width, height = resolution(mode)
    count = frame_count(mode, shot, quick)
    # Keep the temporal filter's cadence identical to the measured path.
    stride = 1 if quick else TARGET_HZ[mode] // 30
    reader = cmd + ["--frames", str(count), "--island-route", shot,
                    "--video-raw", "-", "--video-stride", str(stride)]
    encode = ["ffmpeg", "-loglevel", "error", "-y", "-f", "rawvideo", "-pixel_format", "rgba",
              "-video_size", f"{width}x{height}", "-framerate", "30", "-i", "pipe:0", "-pix_fmt", "yuv420p",
              "-c:v", "libx264", "-preset", "veryfast", "-crf", "16", "-movflags", "+faststart", str(path)]
    with path.with_suffix(".video.log").open("w") as log:
        with subprocess.Popen(reader, stdout=subprocess.PIPE, stderr=log) as stream:
            try:
                status = subprocess.run(encode, stdin=stream.stdout)
            finally:
                stream.stdout.close()
            if stream.wait() or status.returncode:
                raise RuntimeError(f"Video replay failed for {path}")


def write_report(out, info):
    (out / "report.json").write_text(json.dumps(info, indent=2) + "\n")
    title = "Moana Island Scene"
    if info["quick"]:
        title += " — smoke test, reduced sample count"
    lines = [f"# {title}", ""]
    if "preparation" in info:
        prep = info["preparation"]
        lines += [f"With an {prep['cache_at_launch']} cache, the first frame completed after "
                  f"{prep['first_frame_ms'] / 1000:.2f} s and all {prep['groups']} groups were available after "
                  f"{prep['complete_ms'] / 1000:.2f} s.", ""]
    for device in sorted({r["device"] for r in info["runs"]}):
        modes = sorted({r["mode"] for r in info["runs"] if r["device"] == device})
        lines += [f"{device} · {', '.join(modes)}", ""]
    lines += ["Timings exclude capture. Deadlines use GPU completion intervals.",
             "Memory columns show peak scene MiB. Physical I/O is available on Linux and includes process I/O.",
             "", "| Profile | Mode | Camera | Wall FPS | p50 ms | p99 ms | On time | RAM | VRAM | Evictions | Reloads |",
             "|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|"]
    for r in info["runs"]:
        p = r["peak"]
        lines.append(f"| {r['profile']} | {r['mode']} | {r['shot']} | {r['wall_fps']:.1f} | "
                     f"{r['p50_ms']:.2f} | {r['p99_ms']:.2f} | {r['within_budget_pct']:.2f}% | "
                     f"{p['ram']/2**20:.1f} | {p['vram']/2**20:.1f} | {p['evictions']} | {p['reloads']} |")
    if info["runs"] and any(not r["scene_memory_pass"] for r in info["runs"]):
        lines += ["", "**Scene memory limit exceeded.** See report.json for details."]
    stress = [r for r in info["runs"] if r["profile"] == "constrained" and r["shot"] in ROUTES]
    if stress and not any(r["peak"]["evictions"] and r["peak"]["reloads"] for r in stress):
        lines += ["", "**Eviction and reload were not both demonstrated under the constrained budget.**"]
    lines += ["", "See report.json for device, startup, deadlines, pass times, cut convergence and image error.",
              "Image errors include different shader, lighting and tone mapping choices."]
    for path in info["images"]:
        lines += ["", f"![{path}]({path})"]
    for path in info["videos"]:
        lines += ["", f"[{path}]({path})"]
    (out / "README.md").write_text("\n".join(lines) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--bench", type=Path, default=Path("build/vera-bench"))
    parser.add_argument("--scene", type=Path, required=True)
    parser.add_argument("--scene-cache", type=Path, help="Optional destination for stage conversion")
    parser.add_argument("--out", type=Path, default=Path("build/island-report"))
    parser.add_argument("--references", type=Path, help="Optional ref/prmanRenders directory")
    parser.add_argument("--gpu", type=int, default=0)
    parser.add_argument("--sparse-gpu", type=int, help="Separate adapter for sparse runs")
    parser.add_argument("--modes", nargs="+", choices=TARGET_HZ, default=["raster", "rt"])
    parser.add_argument("--profiles", nargs="+", choices=BUDGETS, default=list(BUDGETS))
    parser.add_argument("--shots", nargs="+", choices=CAMERAS + ROUTES, default=CAMERAS + ROUTES)
    parser.add_argument("--quick", action="store_true", help="Fewer frames, same output size. No qualification")
    parser.add_argument("--validate", action="store_true")
    parser.add_argument("--video", action="store_true", help="Capture separate route replays with ffmpeg")
    parser.add_argument("--wait-import", type=int, default=7200, help="Maximum stage conversion time in seconds")
    args = parser.parse_args()
    if args.video and not shutil.which("ffmpeg"):
        parser.error("--video needs ffmpeg")
    out = args.out
    out.mkdir(parents=True, exist_ok=True)
    info = {"quick": args.quick, "runs": [], "images": [], "videos": []}
    scene = args.scene
    if scene.suffix.lower() in (".usd", ".usda", ".usdc"):
        cache = args.scene_cache or out / "scene.vera"
        if not args.references:
            refs = scene.parent.parent / "ref" / "prmanRenders"
            if refs.is_dir():
                args.references = refs
        state = "existing" if cache.exists() else "empty"
        cmd = renderer(args, scene, args.modes[0], args.profiles[0])
        result = run(cmd + ["--scene-cache", str(cache), "--camera", "shotCam", "--wait-import",
                            str(args.wait_import), "--frames", "1"], out / "preparation.log")
        info["preparation"] = dict(cache_at_launch=state, **startup(result))
        scene = cache
    elif args.scene_cache:
        parser.error("--scene-cache requires a .usd, .usda or .usdc input")
    for profile in args.profiles:
        for mode in args.modes:
            cmd = renderer(args, scene, mode, profile)
            for shot in args.shots:
                key = f"{profile}-{mode}-{shot}"
                path = out / key
                frames = frame_count(mode, shot, args.quick)
                if shot in ROUTES:
                    extra = ["--island-route", shot]
                else:
                    extra = ["--camera", shot, "--image", str(path.with_suffix(".ppm"))]
                csv_path = path.with_suffix(".csv")
                output = run(cmd + ["--frames", str(frames), "--csv", str(csv_path)] + extra,
                             path.with_suffix(".log"))
                with csv_path.open(newline="") as f:
                    row = summarize(list(csv.DictReader(f)), output, mode, profile, shot, frames)
                if shot not in ROUTES:
                    ppm = path.with_suffix(".ppm")
                    with Image.open(ppm) as src:
                        im = src.convert("RGB")
                    im.save(path.with_suffix(".png"))
                    ppm.unlink()
                    if args.references:
                        ref = next(args.references.glob(f"island_renderman_{shot}_*k.jpg"), None)
                        if not ref:
                            raise FileNotFoundError(f"Missing reference for {shot} in {args.references}")
                        with Image.open(ref) as image:
                            row["reference"] = compare(im, image, path.with_suffix(".error.png"))
                info["runs"].append(row)
                write_report(out, info)
                if args.video and shot in ROUTES:
                    video = path.with_suffix(".mp4")
                    film(cmd, mode, shot, video, args.quick)
                    info["videos"].append(video.name)
        for shot in args.shots:
            if shot in ROUTES:
                continue
            panels = []
            if args.references:
                with Image.open(next(args.references.glob(f"island_renderman_{shot}_*k.jpg"))) as image:
                    panels.append(("PRMan", image.convert("RGB")))
            for mode in args.modes:
                with Image.open(out / f"{profile}-{mode}-{shot}.png") as image:
                    panels.append((mode, image.convert("RGB")))
            path = out / f"{profile}-{shot}.png"
            gallery(path, shot, panels)
            info["images"].append(path.name)
        write_report(out, info)
    print(out / "README.md")


if __name__ == "__main__":
    main()
