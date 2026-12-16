# KRU at night in Amazon Lumberyard Bistro

These measurements predate the [Balanced and Performance motion update](../kru-motion/README.md). Replaying with the current shader uses the revised filters.

Vera rendered this comparison on an RTX 4080 at **3440 × 1440 output**. All four modes used 427 local lights, full-rate shadows, reflections, AO and diffuse GI at their respective input resolutions, ReSTIR DI and Fast ReSTIR GI. The standard compute path used subgroup filtering, meshlet-ordered alpha hits, opacity micromaps and a compacted KHR BLAS. The [hedge repair](../hedge/README.md) was present in every run.

**Balanced** was the highest-resolution preset to keep at least 99% of frame intervals within 5 ms on both views. **Quality** preserved more detail in lettering, railings and foliage and exceeded 200 FPS on average. Neither result meets a native-resolution 200 FPS target. Native AA remains the viewer default.

## Inspect the results

[Watch the synchronized fly-through](travel-overview.mp4) · [Watch 1:1 crops in motion](travel-detail.mp4) · [Compare the stationary café](cafe-detail.png) · [Compare the moving frame at 2.5 s](travel-detail.png) · [See the repaired hedge with Native AA](hedge.png)

The overview scales each frame to fit its quadrant. The detail clip shows four unscaled 960 × 540 crops. Play the MP4s at 60 Hz or step through them to inspect where a thin object reveals the background. The individual files retain 3440 × 1440 output. For pixel comparisons use the PNGs, which avoid video compression.

| Preset | Internal pixels | Stationary | Moving, 2.5 s | 5-second video |
| --- | ---: | --- | --- | --- |
| Native AA | 3440 × 1440 | [Café](cafe-native.png) | [Street](travel-native.png) | [Native AA](travel-native.mp4) |
| Quality | 2580 × 1080 | [Café](cafe-quality.png) | [Street](travel-quality.png) | [Quality](travel-quality.mp4) |
| Balanced | 1720 × 720 | [Café](cafe-balanced.png) | [Street](travel-balanced.png) | [Balanced](travel-balanced.mp4) |
| Performance | 1147 × 480 | [Café](cafe-performance.png) | [Street](travel-performance.png) | [Performance](travel-performance.mp4) |

## Full-frame timing

Two 600-frame runs per view and preset, in opposite preset orders. Each run starts with 120 warmup frames. FPS uses host wall time for completed work. P99 and the 5 ms fraction use consecutive GPU completion timestamps, including gaps. KRU is the median GPU interval for the reconstruction stage. Saved time is the reduction in mean whole-frame GPU work relative to Native AA on the same view, including reconstruction.

| Camera | Preset | FPS | P99 ms | Frames ≤ 5 ms | KRU ms | Saved ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Café | Native AA | 145.5 | 9.15 | 0 / 1200 | 0.270 | — |
| Café | Quality | 227.8 | 6.03 | 1014 / 1200 | 0.253 | 2.48 |
| Café | Balanced | 412.8 | 3.59 | 1200 / 1200 | 0.241 | 4.45 |
| Café | Performance | 641.2 | 2.55 | 1200 / 1200 | 0.215 | 5.31 |
| Street in motion | Native AA | 151.9 | 8.68 | 0 / 1200 | 0.285 | — |
| Street in motion | Quality | 249.0 | 5.41 | 1119 / 1200 | 0.269 | 2.57 |
| Street in motion | Balanced | 422.1 | 3.35 | 1200 / 1200 | 0.254 | 4.21 |
| Street in motion | Performance | 706.5 | 2.21 | 1200 / 1200 | 0.214 | 5.16 |

All median reconstruction times met the proposed per-preset budgets. The P99 reconstruction intervals across the eight cases ranged from 0.53 to 1.13 ms, exceeding those budgets. The timestamps include intervening barriers and any GPU scheduling delays. Native AA exceeded 8.33 ms in 52 café and 36 moving frames. These results are specific to the two cameras. Presentation, readback and video encoding ran outside the benchmark. All 9,600 timed frames reported full rates for all four effects, no missing pages and no upload failures. This resident Bistro experiment does not contribute to the unfiltered native qualification matrix.

[Summary CSV](summary.csv) · [Individual runs](runs.csv) · [Per-frame timestamps and commands](raw/) · [Capture logs](captures/)

## Image stability and tradeoffs

KRU uses pre-exposed linear HDR, depth-aware spatial reconstruction, material reactivity and confidence estimates from stochastic lighting. The stationary estimator can accumulate subpixel samples on either side of a depth edge when the previous surface remains in the footprint. In motion it uses stricter depth rejection. The [integration notes](../../../docs/reconstruction.md) describe sampling, handling of camera cuts and the optional per-object motion input. Bistro is a static scene with a moving camera. The GPU test exercises independent motion using synthetic inputs.

The first three numeric columns below compare RGB8 values against Native AA in the displayed crops **before encoding**. Motion error includes all 300 captured frames. Change error compares signed frame-to-frame differences using the same pixels and channels. The final column measures stationary flicker as the mean per-pixel standard deviation of display luma in the café crop over 32 frames sampled every other render. Lower is closer to the reference or more stable, respectively. A smoother image can also lose detail. Native AA itself contains stochastic noise.

| Preset | Café mean absolute error | Motion mean absolute error | Change error | Stationary variation |
| --- | ---: | ---: | ---: | ---: |
| Native AA | — | — | — | 1.80 |
| Quality | 2.80 | 5.22 | 6.27 | 1.71 |
| Balanced | 3.26 | 6.23 | 7.25 | 1.72 |
| Performance | 4.31 | 7.85 | 8.48 | 2.18 |

Quality tracks Native AA most closely. The lower presets lose fine detail around the thin lighting wires, the sign text and the distant windows during travel. Performance shows the most obvious softening and broken lines. The earlier display-space implementation measured [2.53 and 2.77 levels of stationary variation](legacy/stationary.log) in Native AA and Quality. The linear HDR update also raised average café crop luma from 56.52 to 59.05 at native resolution. The old build's [single preliminary pass](legacy/summary.csv) had lower reconstruction costs, around 0.18 ms median at Native AA. Its timings are descriptive because they were not interleaved with the final two passes.

An extra [Performance trial](trials/cubic.log) enabled cubic history during smooth motion. The spatial error fell from 7.85 to 7.63, change error rose from 8.48 to 8.52, and median reconstruction time rose from 0.214 to 0.228 ms. The build measured here kept bilinear history for Performance. Quality, Balanced and Native AA could use cubic history in motion.

[Café error](cafe-detail.csv) · [Motion error](travel-detail.csv) · [Stationary variation](stationary.csv) · [Previous Native AA crop](legacy/native-first.png) · [Previous Quality crop](legacy/quality-first.png)

## Reproduce

From the project root, with the corrected pack in place, run the three jobs separately. The moving camera follows the same linear translation in 600 steps. Frame time advances by 1/120 s. Capture renders the entire path and reads every other frame. The input light list matches the viewer's sibling file. The benchmark checks the selected path, ray rates and asset residency. The video step uses roughly 22.2 GiB of temporary space with NumPy, Pillow and FFmpeg.

```sh
cmake --build build --target vera-viewer vera-bench
python3 tools/kru_bistro.py perf --out build/kru-night
python3 tools/kru_bistro.py capture --out build/kru-night --scratch build
python3 tools/kru_bistro.py stability --out build/kru-night
cd build
./vera-viewer --scene bistro/exterior.vera --rt --night --preset balanced
```

[Linux tests](ctest.log) · [Viewer smoke test](viewer.log) · [Separate validation runs](validation.log) · [Replay code](../../../tools/kru_bistro.py)

Scene adapted from Amazon Lumberyard, [Bistro v5.2, ORCA](https://developer.nvidia.com/orca/amazon-lumberyard-bistro), [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Vera uses [converted static geometry and materials](../../../docs/bistro.md), corrected hedge normals and its own nighttime lighting.
