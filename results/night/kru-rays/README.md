# Bistro at night with KRU and ray denoising

**Quality averaged 239.6 FPS** on the RTX 4080 at 3440 × 1440 with full ray tracing and the new filter. It kept all 1,200 timed frames within 8.33 ms. Native AA averaged 143.9 FPS and missed that budget on 113 frames. In Performance mode the stationary street view showed 53.4% less temporal luma variation, with a small loss on high-contrast edges during motion.

[View the motion still](motion.png) at its original size to compare the window frames, railings and lights. Each panel shows 960 × 540 output pixels without scaling. The left column uses the previous renderer and the right column combines the updated [KRU reconstruction and ray denoiser](../../../docs/reconstruction.md). Native AA is above Quality.

![Unscaled motion crops midway through the camera move](motion.png)

The local video files come from separate capture runs. The five-second `motion.mp4` and `performance.mp4` comparisons use the same crop at 60 Hz. The full-frame clips `new-native.mp4` and `new-quality.mp4` show the updated renderer at 3440 × 1440. Their matching PNGs show the middle frame before video compression.

## What the filter changes

KRU now checks whether a moving silhouette still covers a nearby sample before reusing its history at Quality and Native AA. Cubic history sampling preserves more of the fine structure through repeated reprojection. These checks apply to jittered camera motion without supplied object vectors.

ReSTIR selects and reuses light and diffuse path samples. A new Slang compute pass filters the remaining stochastic lighting before KRU. Its weights use surface identity, normal, depth and brightness. It leaves primary emission and sharp mirror detail out of the neighborhood filter. KRU also accumulates more history on steady, noisy surfaces. The ray budget stays fixed. The three columns in the image tests and the three variants in the timing table separate the effects of the two changes.

## Timing

The desktop RTX 4080 used NVIDIA driver 620.73.04 on Linux. The [Bistro exterior](../../../docs/bistro.md) was resident with [427 local lights](../bistro.lights), ReSTIR DI, Fast ReSTIR GI, compute ray queries, meshlet hit ordering, opacity micromaps and compacted BLAS. Shadows, reflections, AO and GI ran at full input rate throughout. No timed frame had missing pages or failed uploads.

The `old` build was 3b9da50. Both `kru` and `new` used the same updated binary with `--no-denoise` and `--denoise`, respectively. Each variant ran twice with reversed order on the second run. Each run had 120 warmup and 600 timed frames. The camera followed the same route at a fixed 1/120 s simulation step. FPS measures offscreen throughput including completion. The 99th percentile and deadline counts use frame completion intervals. GPU medians use device timestamps. Video readback and encoding were excluded from timings.

| Preset and input | Variant | FPS | Median GPU, ms | Median KRU, ms | P99, ms | ≤ 8.33 ms¹ | ≤ 5 ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Native AA · 3440 × 1440 | old | 155.9 | 6.226 | 0.296 | 8.615 | 1,168 | 0 |
| | kru | 155.9 | 6.222 | 0.299 | 8.367 | 1,186 | 0 |
| | new | 143.9 | 6.632 | 0.302 | 9.896 | 1,087 | 0 |
| Quality · 2580 × 1080 | old | 246.6 | 3.871 | 0.282 | 5.591 | 1,200 | 1,104 |
| | kru | 243.3 | 3.891 | 0.284 | 5.623 | 1,200 | 1,081 |
| | new | 239.6 | 4.011 | 0.288 | 5.645 | 1,200 | 1,072 |
| Performance · 1147 × 480 | old | 681.5 | 1.355 | 0.241 | 2.259 | 1,200 | 1,200 |
| | kru | 683.9 | 1.360 | 0.241 | 2.272 | 1,200 | 1,200 |
| | new | 680.0 | 1.378 | 0.234 | 2.223 | 1,200 | 1,200 |

¹ The exact 120 FPS threshold is 1,000/120 ms. Meeting the 99% target requires at least 1,188 of 1,200 frames. Quality reached 89.3% at the more demanding 5 ms threshold. Only Performance passed that threshold on this route. Balanced was outside this timing study.

Enabling denoising increased median GPU frame time by 0.409 ms at Native AA, 0.120 ms at Quality and 0.023 ms at Performance compared with updated KRU alone. These are differences in whole-frame medians. The guide writes and spatial filter are included in the lighting timestamp. Small timing differences can vary between runs.

[Summary](summary.csv) · [Individual runs](runs.csv) · [Frame timings and commands](raw/) · [Capture commands](captures/)

## In motion

The moving captures contain every second rendered frame, for 300 samples at 60 Hz. At 1.25, 2.50 and 3.75 seconds we compared the uncompressed image to a stationary reference at the same pose. We repeated the reference capture at each preceding video frame’s pose to measure the signed change in each RGB channel. Each reference averages 32 original Native AA images sampled every other frame after warmup. These references reduce stochastic noise but still contain reconstruction error.

Each cell shows the mean over three sampled positions in the order **original → KRU only → KRU with denoising**. Units are RGB8 levels. Temporal error measures the absolute difference between the moving and reference frame-to-frame changes. Edge error uses both ends of horizontal and vertical pairs differing by more than 15 levels in the reference channel.

| Preset | Mean absolute error | Edge error | Temporal error |
| --- | ---: | ---: | ---: |
| Native AA | 2.408 → 2.320 → 2.123 | 9.674 → 7.626 → 7.463 | 3.214 → 3.062 → 2.714 |
| Quality | 2.655 → 2.497 → 2.264 | 11.406 → 8.838 → 8.738 | 3.509 → 3.242 → 2.851 |
| Performance | 3.349 → 3.349 → 3.151 | 13.351 → 13.351 → 13.462 | 3.956 → 3.956 → 3.647 |

Most of the edge improvement at Native AA and Quality comes from the KRU changes. Performance already had that motion logic. Filtering reduces its temporal error by 7.8% at the sampled positions while increasing edge error by 0.8%. Thin wires can still fade. These [measurements](detail.csv) cover a moving camera in a static scene and do not characterize independently moving objects.

## Stationary speckle

The [fixed street test](static.csv) uses 32 uncompressed Performance frames per version, including jitter. We measured the population standard deviation of display luma over time at each pixel, then averaged over the full screen. The mean fell from 1.685 to 0.785 levels. The share of pixels above four levels fell from 6.65% to 1.98%. Mean luma shifted from 52.00 to 51.55 on the 0–255 scale. This test includes the new stationary history rules as well as the ray filter.

The local `noise.mp4` holds each sample for four video frames to show variation at 15 samples per second. The still below shows the bookshop and bakery at output pixel size.

![Performance before and after at the bookshop and bakery](noise.png)

## Replay

Start in the project root with the current release build configured, the exterior pack at `build/bistro/exterior.vera`, Slang on PATH, Python with NumPy and Pillow, and FFmpeg with libx264. Allow 58 GiB of scratch space on disk. Run the timing trials with the viewer closed.

```sh
original=$(mktemp -d)
git archive 3b9da50 | tar -x -C "$original"
cmake -S "$original" -B "$original/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$original/build" --target vera-bench
cmake --build build --target vera-bench
out=build/kru-rays
raw="$out/frames"
python3 tools/kru_motion_trials.py perf --ray-study --pairs 2 --before "$original/build" --out "$out"
python3 tools/kru_motion_trials.py capture --ray-study --before "$original/build" --raw "$raw" --out "$out"
python3 tools/kru_ray_metrics.py --raw "$raw" --out "$out"
python3 tools/kru_ray_media.py --raw "$raw" --out "$out"
python3 tools/kru_ray_media.py --raw "$raw" --out "$out" --noise-only
```

In the viewer, try `build/vera-viewer --scene build/bistro/exterior.vera --rt --night --preset quality`. Add `--no-denoise` to isolate KRU. The viewer enables denoising by default at night with any active KRU preset. The library and benchmark require an explicit request.
