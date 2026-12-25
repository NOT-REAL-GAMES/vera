# Benchmarking Vera

Run the offscreen benchmark from the repository root. It uses Vulkan timestamps and a monotonic host clock. It excludes the window system, display refresh and presentation. Record the GPU, driver, compiler settings, resolution, renderer configuration, scene pack and cache state with each result. Keep the GPU free of other work during performance tests.

```sh
cmake --build build --target vera-bench vera_route
build/vera-bench --help
```

## Million-triangle baseline

```sh
build/vera-bench --verify --path all
build/vera-bench --gate --path all --frames 5000 --warmup 500 --repeat 2 --csv build/grid.csv
build/vera-bench --gate --path auto --calibrate --cache build/grid.cache --csv build/auto.csv
```

Both workloads submit one million visible triangles. One uses a single grid and the other uses 1,000 patches. The untimed ID and depth test checks two poses for full triangle coverage, valid pixels and changed depth. Run validation separately from timed trials.

The grid gate requires native 3440 × 1440, at least 1,000 measured frames and at least 1,000 FPS of wall-clock throughput for each selected workload and path. The interval percentiles are diagnostics here. The default workload is both. `--path all` compares indexed, mesh, indexed shader object and mesh shader object draws. It includes individual and indirect draws for patches. Repeating reverses the path order on even runs.

The mesh shader object path links its mesh and fragment shaders. RADV on the Raphael iGPU (Mesa 26.0.3) hangs the GPU when an unlinked mesh shader object writes a per-primitive output, and the grid's mesh shader writes the primitive ID that way. Linked objects and pipelines run the same shader correctly. On the RTX 4080 the linked and unlinked pairs timed the same (0.131 ms GPU median for both). `VERA_LINK_MESH_OBJECTS=0` restores the unlinked pair, for comparisons and for retesting a newer driver. Expect a GPU reset if the driver still has the bug.

`--path auto --calibrate` samples alternatives during warmup. The timed phase disables further sampling. The CSV shows the selected path ID and completed calibration samples for each frame. A cache supplied with `--cache` can retain a previous choice. Use a fresh filename to measure a fresh calibration.

## Native scene qualification

The [asset tools](assets.md) create the three profile packs. The driver accepts either `small.vera` or `profile-small.vera` in the selected directory and the corresponding names for large and massive. It checks the profile header, district count and minimum file size. It only creates missing packs when passed `--generate`. Generating all three needs NumPy and more than 322 GiB free.

| Profile | Full-detail texture data | RAM budget | VRAM budget |
| --- | ---: | ---: | ---: |
| Small | 2 GiB | 8,192 MiB | 4,096 MiB |
| Large | 64 GiB | 32,768 MiB | 10,240 MiB |
| Massive | 256 GiB | 32,768 MiB | 10,240 MiB |

```sh
python3 tools/qualify.py --dry-run
python3 tools/qualify.py --asset-dir build --gpu 0 --out results/native
python3 tools/qualify.py --asset-dir build --profiles large massive --district 1 --out results/lap1
```

The default matrix runs six cases, one raster and one ray query lap on each pack. One lap traverses five consecutive ten-second environments. Selecting district 1 starts the clock at 50 seconds. A lap only touches the local working set. Use the separate `vera-stream` sweep and OS storage counters to investigate beyond-RAM traffic. The RAM and VRAM budgets cover streamed assets. Resource heaps, renderer targets and process memory can be larger.

| Mode | RT mask | Target | Frame budget | Frames per segment | Maximum misses per segment | Frames per lap |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Raster | 0 | 240 FPS | 1000 / 240 ms | 2,400 | 24 | 12,000 |
| Ray queries | 15 | 120 FPS | 1000 / 120 ms | 1,200 | 12 | 6,000 |

The scene gate runs at native 3440 × 1440, with either temporal mode 0 or native filter 4. Each frame advances by exactly one target period of simulated time. Warmup holds the first pose. Its final GPU timestamp anchors the first measured interval. RT uses adaptive sampling and requires all four effects within their configured limits throughout the lap. The raw rates are recorded alongside residency, bytes read, geometry revisions and upload failures.

An interval is the time between successive GPU completion timestamps, including gaps in submission. The benchmark accounts for timestamp wrap using the queue's valid bits. An interval over the exact budget counts as a miss. Each segment **and** the complete lap must have at least 99% of intervals within budget. A fast segment cannot hide missed deadlines elsewhere. The benchmark exits with 0 on success, 2 on a missed gate and 1 on an execution error. The driver continues through missed gates to collect the other cases.

Each driver run writes individual frame CSVs, logs with the command line and `summary.csv`. The summary reports each environment from 0 to 4 and a whole-lap row. `interval_result` describes the row. `case_result` requires all six rows to pass. Inspect `peak_missing` and `upload_failures` before attributing speedups to rendering improvements. Passing the interval threshold alone does not prove matched image detail. Use a new output directory for each experiment.

## Reference resolutions and reconstruction

```sh
python3 tools/qualify.py --profiles small --multi-resolution --scales 100 75 50 25 \
    --sampling both --temporal 2 --native-filter --frames 500 --out results/reference
```

This comparison covers 1920 × 1080, 2560 × 1440, 3440 × 1440 and 3840 × 2160. The scales apply separately to width and height. Sampling can be fixed or jittered. `--native-filter` uses temporal mode 4 at 100% for both. Without this flag the fixed native run bypasses temporal filtering. Reduced resolutions use the requested [reconstruction preset](reconstruction.md).

An explicit `--frames` in the Python driver distributes the requested count evenly over the full 50 seconds. This changes the camera step and marks the results as comparisons. Omit that option for the full-length runs. Only native target-resolution cases at the required step are eligible for qualification. `--multi-resolution` and `--scales` are independent. Use `--pipeline forward`, `--pipeline prepass` or `--pipeline deferred` for separate experiments.

## Close-up foliage and open street

```sh
build/vera-bench --scene build/route.vera --width 1280 --height 720 \
    --eye 4.9 3.6 -117.8 --target 5.21 3.55 -119.42 --time 24 \
    --rt 15 --fixed --deferred --frames 360 --warmup 120 \
    --csv build/leaves.csv --image build/leaves.ppm
python3 tools/foliage.py --images --out results/foliage-check
```

`--eye` and `--target` take distinct world-space points. With no motion options the camera and scene time stay fixed during warmup and measurement. Stochastic sampling still advances each frame. `--fixed` holds enabled ray effects at their maximum sampling rates. Manual poses cannot be used with `--gate` or `--teleport`.

For a moving replay, add `--dolly X Y Z` to translate both points over the measured frames, `--yaw-swing DEGREES FRAMES` to oscillate the view about world Y, or both. The camera holds the initial pose during warmup. Yaw starts at zero and follows a sine wave with the supplied amplitude (up to 180°) and period (at least four frames). Only moving manual cameras accept a nonzero `--step`.

To [check sparse lighting during rapid turns](../results/amd-bistro/README.md#sparse-lighting-in-motion), record three cycles with no translation. The analysis compares tiles at identical camera poses one period apart. Use `--reference full.rgba` instead of `--period 16` to compare adjacent frame changes against a matched full-rate capture, including during translation.

```sh
build/vera-bench --scene build/bistro/exterior.vera --sparse-rt 2x4 --budget 16.67 \
    --width 960 --height 600 --temporal 4 --scale 100 --jitter \
    --eye -12 3.7 5 --target -2.2 3.5 -1.3 --yaw-swing 14 16 \
    --warmup 48 --frames 48 --video-raw build/swing.rgba
python3 tools/sparse_motion.py 960 600 build/swing.rgba --period 16
```

The foliage script compares the close-up against a street control with `--eye 0 2 -21 --target 0 2 -8 --time 12`. It tests forward shading, depth prepass and deferred visibility with masks 15 and 0. It reverses path order between rounds and checks for stable residency, no missing detail, no upload failures and full scheduled ray rates. Increase warmup if streaming has not settled.

The world CSV field `as_bytes` (`VeraMetrics.ray_bytes`) counts the ray builder’s live Vulkan buffer allocations when Vera records that frame. It includes host-visible uploads and device-local buffers. Use the first frame of a zero-warmup run to measure initial allocations. Use a later frame after the build ticket has been collected for steady-state comparison. A compacted replacement can temporarily overlap its source. The separate `vram` column covers scene resources. Neither counter measures total GPU memory use.

The world CSV separates GPU time for acceleration structures, setup including shadows and probes, visibility or depth prepass, opaque lighting, glass, reconstruction and final delivery. `gpu_ms` spans the complete recorded work. Stage medians can come from different frames. Use `interval_ms` and its p99 for pacing, and compare GPU stages on matched frames to locate bottlenecks.

## Moana Island Scene

Use an unpacked, local copy of the [Moana Island Scene](https://www.disneyanimation.com/resources/moana-island-scene/). The reporting tool uses Python and Pillow. Direct USD opening also requires the importer. Point `--scene-cache` at a new file to measure conversion from an empty scene cache. This leaves the operating system's file cache untouched.

```sh
python3 tools/island_bench.py --scene /path/to/island/usd/island.usda \
    --scene-cache build/island/scene.vera --out build/island/desktop --gpu 0

python3 tools/island_bench.py --scene build/island/scene.vera \
    --modes sparse --gpu 1 --out build/island/integrated
```

The first command records startup while rendering, waits for all groups, then reopens the cache for each measurement. The second uses the portable cache and its sibling shards on the selected adapter. With a prebuilt cache add `--references /path/to/island/ref/prmanRenders` for the reference gallery. The stage command finds the sibling references automatically. Use `--quick` for short functional checks. Add `--video` to replay the routes through FFmpeg in separate untimed passes. Short videos from `--quick` use accelerated playback.

| Mode | Output | Settings | Deadline |
| --- | --- | --- | ---: |
| raster | 3440 × 1440 | Native, no ray effects | 240 FPS |
| rt | 3440 × 1440 | Native, fixed full-rate mask 15 | 120 FPS |
| sparse | 1280 × 800 | KRU Performance, adaptive 2×4 ray grid | 60 FPS |

Each profile runs the seven authored cameras with their own lenses. `--island-route flight` moves through their positions in 60 simulated seconds with the shotCam lens. `--island-route cuts` jumps between seven poses every two seconds. Both use frame indices to reproduce the path independently of rendering speed. Run a single camera or a cut sequence with the following commands.

```sh
build/vera-bench --scene build/island/scene.vera --camera shotCam --width 3440 --height 1440 \
    --rt 15 --fixed --settle-ms 2000 --warmup 120 --frames 300 --image build/shot.ppm
build/vera-bench --scene build/island/scene.vera --island-route cuts --width 3440 --height 1440 \
    --ram-mib 2048 --vram-mib 1024 --rt 15 --fixed --csv build/cuts.csv
```

Normal and constrained scene budgets are respectively 8/4 GiB and 2/1 GiB of RAM/VRAM. Inspect `report.json` and the CSV traces for deadline compliance, GPU timings, fallbacks, eviction, reload, active instances and meshlet counts. `bytes_read` tracks logical page traffic. On Linux, `physical_bytes_read` comes from process I/O and can remain zero with a warm filesystem cache. Check for both evictions and reloads before inferring streaming pressure. The separate synthetic sweep remains useful for larger-than-RAM datasets.

The gallery includes 1:1 center crops. RGB error maps and aggregate errors compare display-space results to the supplied PRMan renders and include differences in lighting, water, shading and tone mapping. Keep these local alongside the benchmark cache. Each camera's optional still is captured after its timed frames.
