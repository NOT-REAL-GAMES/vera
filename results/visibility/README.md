# Fast ReSTIR GI visibility in the Bistro

At native **3440 × 1440** on the RTX 4080, the optimized Fast ReSTIR GI path gained **3.4–6.7%** over the previous Fast kernel. Only the canopy averaged more than 200 FPS. No view met the goal of 99% of frames within 5 ms. The shared AO and GI path remains the fastest option and the default.

[Eight-second comparison](awning.mp4) · [Crop measurements](awning.csv) · [All timings](comparison.csv) · [Quality data](quality.log) · [Visibility counters](counters.csv)

![Café awning with shared AO and GI, previous Fast ReSTIR and optimized Fast ReSTIR from left to right](awning.png)

## What to look for

Watch the grain on the shaded wall between the trees in the [quarter-speed clip](awning.mp4). The left side uses the shared ray alone. The right adds optimized Fast ReSTIR GI. The lower row amplifies the absolute change from the preceding frame by 8. A bright edge can also mean projection jitter. The two native 480 × 240 crops use the same camera, 96 warmup frames and 240 recorded frames. The sequence advances at a simulated 120 Hz and plays at 30 Hz.

A diffuse ray might find a sunlit patch of wall through a gap. ReSTIR lets nearby surfaces or later frames try that path again. It combines samples using weights that favor useful contributions. This can reduce noise when a good path is hard to find. See [ReSTIR GI](https://research.nvidia.com/publication/2021-06_restir-gi-path-resampling-real-time-path-tracing) and the [original direct lighting algorithm](https://research.nvidia.com/labs/rtr/publication/bitterli2020spatiotemporal/).

This daylight preset has one sun and disables the procedural lamps. Vera resamples only the diffuse bounce with its shared AO term. Sun shadows and reflections retain their own queries. Fast mode still takes a fresh sample at every surface pixel, considers at most one previous proposal, mixes 65% of the resampled estimate with 35% of the fresh one and uses the existing temporal color filter. Neither the number of bounces nor the material detail increases.

In the awning crop the RMS frame-to-frame change fell from 5.406 to 5.159 RGB8 levels, **4.6%**. For the settled café frame as a whole it fell from 5.185 to 5.075, **2.1%**. Both measurements include jitter and filtering. The effect is subtle in stills. Fast ReSTIR takes 75.59 MiB of additional history and lost 5.5–8.4% of FPS against shared AO and GI in this run.

## Performance

Linux, RTX 4080, resident exterior, daylight, deferred compact hits, scale 100%, jittered temporal setting 4, fixed shadows, reflections, AO and GI at 100%. Each cell uses one run with 240 warmup and 1,000 measured frames. Order rotates with camera. All 12,000 measured frames had full coverage of the four effects, zero missing pages and zero upload failures. GPU clocks and desktop activity can vary across runs.

| Camera and native captures | Shared FPS | Prior Fast FPS | New Fast FPS | Gain | New p99 | ≤5 ms | ≤8.33 ms |
|---|---:|---:|---:|---:|---:|---:|---:|
| Café | [167.6](corner-shared.png) | [150.5](corner-strict.png) | [155.6](corner-fast.png) | 3.4% | 8.431 ms | 0.0% | 98.8% |
| Bookshop | [208.8](street-shared.png) | [188.1](street-strict.png) | [197.3](street-fast.png) | 4.9% | 6.680 ms | 53.7% | 100% |
| Canopy | [230.8](canopy-shared.png) | [198.2](canopy-strict.png) | [211.4](canopy-fast.png) | 6.7% | 6.310 ms | 74.1% | 100% |
| Moving camera | [186.7](travel-shared.png) | [165.2](travel-strict.png) | [174.5](travel-fast.png) | 5.6% | 7.471 ms | 18.4% | 100% |

FPS is elapsed benchmark throughput. The budget counts and p99 use GPU completion intervals, including gaps between submissions. The GPU and lighting medians in the [CSV](comparison.csv) measure work within the frame. These are offscreen runs. The canopy's p99 increased slightly from 6.234 to 6.310 ms despite the better mean. The café still missed the 120 FPS goal of 99% within 8.33 ms by two frames out of 1,000.

## Which work changed

- [Slang lighting](../../shaders/lighting.slang) shares the compact alpha coverage test. A dedicated blocker query ends at the first accepted triangle without building a closest-hit payload. Fast mode uses it for sun shadows and reused paths. Foliage still gets the cutout test.
- [Resampling](../../shaders/restir.slang) retains the evaluated display contribution and packs history only for the elected pixel of each 2 × 2 block. All reused winners saved to a GI reservoir get a visibility ray.
- The remaining pixels can skip that query when the normalized, mixed display value and the fresh fallback differ by at most 12/255 in every channel. No unchecked path enters the reservoir. A missed blocker can still cause a small local lighting error. The bound applies to one decision before RGB8 quantization and temporal filtering. Filtered color can carry errors to later frames.
- The CMake setting `VERA_GI_VISIBILITY_LIMIT` accepts integers from 0 through 255. Zero checks every reused winner with the optimized kernel. The full-resolution `--restir-gi` path always checks all reused winners.

## What the approximation cost

An [instrumented copy](counters.py) traced **every** reused winner, including rays that production would skip. It kept production decisions for history and exported flags at the last frame of 96 warmup plus 15 measured frames per camera. These four snapshots characterize the cameras at those poses. They are separate from the timed runs.

| View | Reused winners | Skipped checks | Skipped rays hitting blockers | Share of all surface pixels | Skipped history writers |
|---|---:|---:|---:|---:|---:|
| Café | 1,629,955 | 56.96% | 19,185 | 0.394% | 0 |
| Bookshop | 1,867,085 | 54.88% | 11,961 | 0.247% | 0 |
| Canopy | 1,261,677 | 60.86% | 20,907 | 0.497% | 0 |
| Moving camera | 2,030,964 | 42.85% | 8,992 | 0.182% | 0 |

The maximum per-decision change at a missed blocker was at most 12 RGB8 levels, rounding up to 1/256 of a level. The audit also checks owner selection, blocked fallback and sky pixels.

The [separate paired capture](quality.log) compares previous Fast and optimized Fast at matching frames, after the complete temporal color filter. Errors use RGB8 values. The last column counts pixels differing by more than eight levels in at least one channel.

| Window | Frames | Mean absolute change | RMS change | Pixels over 8 |
|---|---:|---:|---:|---:|
| Café after cut | 8 | 0.0081 | 0.1325 | 0.00176% |
| Café settled | 16 | 0.0113 | 0.1211 | 0.00069% |
| Canopy | 8 | 0.0140 | 0.1265 | 0.00024% |
| Moving camera | 8 | 0.0068 | 0.1077 | 0.00121% |

The settled café image's RMS difference to a separate 64-frame mean of the shared path was 4.579 for shared, 4.459 for previous Fast and 4.459 for optimized Fast. This is a consistency check against Vera's own renderer. A physically accurate reference would require a separate integrator. The 8 × 8 block error increased slightly from 1.076 for shared to 1.086 for optimized Fast.

## How much comes from skipping rays?

A [second comparison](limits/comparison.csv) used the optimized kernel on both sides. Each view ran in the order 0, 12, 12, 0 with 120 warmup frames and 600 timed frames per run. The table averages the two FPS readings for each tolerance. The 0 setting validates every reused sample. All four effects stayed at 100%.

| Camera | Check every winner | Limit of 12 | Change |
|---|---:|---:|---:|
| Café | 157.25 | 158.50 | +0.8% |
| Bookshop | 196.40 | 199.20 | +1.4% |
| Canopy | 204.65 | 206.45 | +0.9% |
| Moving camera | 168.95 | 171.60 | +1.6% |

This small incremental gain is within the spread of some repeat runs. Lighting medians improved at the bookshop and in motion, and were flat or slightly worse at the café and canopy. The overall speedup also includes the dedicated visibility query, cached contributions and selective packing. Skipping half the **revalidation** queries affects a small fraction of the frame. Every surface still has fresh diffuse and reflection work, and adjacent GPU lanes can need different amounts of traversal. See [the isolated quality comparison](limits/quality.log).

## Reproduce

Use the Linux Release build and [Bistro pack](../../docs/bistro.md) with Slang, CMake, Ninja, GNU patch, Python with NumPy, FFmpeg with drawtext and libx264, and a C++23 compiler. Run in the project root with the default 12-level setting. The updated build lives in `build`. The baseline script recreates the earlier shader in an isolated source tree with [the reverse diff](previous.patch).

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DVERA_GI_VISIBILITY_LIMIT=12
cmake --build build -j8
bash results/visibility/baseline.sh
bash results/visibility/bench.sh
bash results/visibility/limit.sh
bash results/visibility/quality.sh >build/visibility/results/quality.log
STRICT_BIN=build/visibility/fullcheck bash results/visibility/quality.sh --direct-only >build/visibility/results/limits/quality.log
python3 results/visibility/counters.py >build/visibility/results/counters.csv
bash results/visibility/film.sh
python3 results/visibility/compare.py results/visibility
tools/bistro_view.sh rt corner --restir-fast
```

The default result directory is `build/visibility/results`. The comparison scripts use `strict` for the original Fast binary, `fast` for the optimized kernel and `shared` for shared AO and GI alone. In the separate limits quality log, `strict` refers to the optimized kernel built with the limit set to zero. The main audit verifies library hashes, active renderer paths, expected memory, native image dimensions, per-frame coverage, timing percentiles and residency. Avoid unrelated GPU work during measurements.

[All 15 Linux tests, synchronization checks, 33 SPIR-V module checks and an odd-size Vulkan validation run](validation.log) passed. [The zero-limit build](fullcheck.log) passed both ReSTIR tests. Windows x64 cross-compilation and linking passed. Runtime tests used Linux only.

Scene assets from [Amazon Lumberyard Bistro, 2017, via ORCA](https://developer.nvidia.com/orca/amazon-lumberyard-bistro), [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Vera converted the exterior geometry and materials and applied custom daylight, cameras and cropping.
