# Bistro at native 3440 × 1440 with full ray tracing

**Historical comparison.** In this report, “default” refers to the independent AO version measured at the time. It is now available with `--independent-ao`. The [current renderer](../restir/README.md) uses the shared ray by default on the eligible compute path and offers ReSTIR GI as an experiment.

The new compute path runs **37.6–45.6% faster** in four RTX 4080 tests with shadows, reflections, ambient occlusion (AO) and diffuse global illumination (GI) at full rate. The bookshop and canopy exceed 200 FPS on average. **None of the four runs meet the stricter target of 990 out of 1,000 frames within 5 ms.** All four meet the corresponding 120 FPS target.

## Compare the renders

- [Previous full RT above, new default below](full-rt.mp4)
- [Separate AO and GI rays above, experimental shared ray below](shared-ao-gi.mp4)

Both 14-second videos replay 420 matched camera poses. Each half was rendered at native resolution and reduced to 1720 × 720 for playback. Use the full-resolution PNGs below to judge grain, foliage and contact shadows. In the café frame, the red awning, wall lantern and backlit evergreen are on the left side of the street. The 480 × 240 detail starts at pixel (362, 515) from the top left.

| View | Previous fragment path | Default compute path | Shared-ray experiment |
| --- | --- | --- | --- |
| Café corner | [Previous](corner-reference.png) | [Default](corner-rt.png) | [Shared](shared/corner-rt.png) |
| Bookshop | [Previous](street-reference.png) | [Default](street-rt.png) | [Shared](shared/street-rt.png) |
| Tree canopy | [Previous](canopy-reference.png) | [Default](canopy-rt.png) | [Shared](shared/canopy-rt.png) |
| Moving street, last pose | [Previous](travel-reference.png) | [Default](travel-rt.png) | [Shared](shared/travel-rt.png) |

## Full-rate measurements

| Camera | Previous → default FPS | Gain | Median GPU ms | Median lighting ms | Default p99 ms | ≤5 ms | ≤8.333 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Café corner | 119.3 → 164.1 | 37.6% | 8.199 → 5.718 | 6.528 → 4.388 | 7.714 | 0 | 1,000 |
| Bookshop | 145.8 → 203.6 | 39.6% | 6.713 → 4.630 | 5.241 → 3.382 | 6.570 | 682 | 1,000 |
| Tree canopy | 142.4 → 207.4 | 45.6% | 6.757 → 4.416 | 5.741 → 3.715 | 6.512 | 682 | 1,000 |
| Moving street | 122.3 → 173.8 | 42.1% | 7.867 → 5.691 | 6.103 → 4.107 | 7.621 | 178 | 997 |

These are Linux offscreen runs on a GeForce RTX 4080. Each run warms up for 240 frames and measures 1,000 completions. Both paths use deferred visibility, the same resident daylight scene, native scale, jitter and native temporal filtering. All 8,000 measured frames kept the four effect rates at 1.0 with no missing pages or upload failures. The test alternates which path runs first across views. Each view has one run per variant. Camera coverage and timing variation limit generalization.

FPS measures completed throughput over wall time. The p99 is the 990th sorted interval between completions. The last two columns count intervals within each deadline. The raw log's misses use the 120 FPS budget. GPU and lighting medians come from timestamps, with lighting included in GPU time. Neither the FPS nor the timestamps isolate PCIe latency or measure input-to-display latency. Screenshots, diagnostic instrumentation and video encoding run separately from the timed workload.

[Timing summary](comparison.csv) · [Audit script](compare.py) · [Café baseline CSV](corner-reference.csv) · [Default CSV](corner-rt.csv) · [Validation runs](validation.log)

## What changed

The [Slang compute shader](../../shaders/coherent.slang) groups 32 invocations in 8 × 4 tiles. A rotating, stratified sequence gives nearby lanes similar directions while assigning each pixel its own sample. It completes reflection and GI traversal before fetching the two hit materials. It skips the sun query only when direct illumination is zero. Reflections and GI remain independent one-bounce estimates. AO still uses a separate direction.

The eligible NVIDIA path packs each secondary hit's triangle data into [32 bytes](../../src/hit_cache.hpp), reducing this scene's allocation by 86.43 MiB. Normals use octahedral encoding. The fast path requires UVs that round-trip through half precision. Filtered texture alpha can differ slightly from explicit interpolation near a cutout threshold. These changes and the new sampling pattern can change individual pixels. The table measures the combined changes. It cannot attribute the entire gain to scheduling alone.

The previous path is selectable with `--reference-rt` or `VERA_REFERENCE_RT`. Ineligible devices, materials, render modes and sample rates have fallback paths. See the [current frame and ray pipeline](../../docs/rendering-pipeline.md) for eligibility, bounce limits, materials, alpha traversal, temporal filtering and history rejection.

## Ray and alpha diagnostics

![Café query count above and alpha candidate activity below](corner-diagnostic.png)

The upper map shows four queries in amber, three in teal and sky in navy. The lower map marks pixels with at least one rejected RT alpha candidate in pink. Cyan means all tested candidates passed. Dim pixels had no RT alpha candidates. A rejection continues the same query. These counters exclude primary raster coverage.

| Final pose | Queries per output pixel | Queries per surface pixel | RT alpha tests | Rejected candidates |
| --- | ---: | ---: | ---: | ---: |
| Café corner | 3.744 | 3.814 | 6,286,285 | 3,968,965 |
| Bookshop | 3.506 | 3.593 | 4,131,758 | 2,302,298 |
| Tree canopy | 3.088 | 3.638 | 11,989,195 | 7,278,704 |
| Moving street | 3.640 | 3.647 | 5,053,458 | 3,573,628 |

A [separate instrumentation build](ray_counts.py) preserves projection jitter and bypasses the final color blend to read integer counters at the screenshot poses. The canopy tests almost twice as many alpha candidates as the café while rendering faster. Candidate count alone cannot predict frame time.

[All counters and hit counts](ray-counts.csv) · [Canopy queries](canopy-queries.png) · [Canopy alpha activity](canopy-alpha.png)

## Can AO and GI reuse one ray?

The [isolated experiment](shared_probe.sh) derives AO from the first 1.3 m of the diffuse GI query. This eliminates one independent query per visible surface pixel. It leaves the reflection and sunlight queries alone. These runs were taken later, without interleaving, so small timing differences may be run-to-run variation.

| Camera | Separate → shared FPS | Shared p99 ms | Shared frames within 5 ms |
| --- | ---: | ---: | ---: |
| Café corner | 164.1 → 168.3 | 7.553 | 0 |
| Bookshop | 203.6 → 215.2 | 6.133 | 739 |
| Tree canopy | 207.4 → 228.1 | 5.469 | 866 |
| Moving street | 173.8 → 174.1 | 7.529 | 191 |

The shared experiment retains the four effects but changes their estimator. Vera multiplies incoming diffuse radiance by AO. Sharing a direction correlates those factors. Their expected product can differ from the product of independent averages by their covariance, so accumulating more frames can leave a brightness shift. **The default keeps separate rays.**

### Image quality at the café

The [quality test](quality.cpp) compares 16 frames (96–111) with the mean of 64 later frames (160–223) from the previous renderer. This is a noisy same-renderer reference for a stationary camera. Each value uses display RGB on a 0–255 scale. Temporal RMS measures differences between consecutive test frames. The final column measures RMSE after averaging each aligned 8 × 8 block, which gives more weight to broad brightness shifts than isolated grain.

| Path | Mean absolute error | RMSE | Temporal RMS | RMSE of 8 × 8 means |
| --- | ---: | ---: | ---: | ---: |
| Previous | 2.816 | 4.754 | 5.150 | 0.885 |
| Default | 2.665 | 4.597 | 5.151 | 1.072 |
| Shared | 2.769 | 4.717 | 5.185 | 1.300 |

The new default reduces pixel error against that reference, with similar frame-to-frame changes and higher block error. Sharing AO and GI raises the block error by a further **21.3%** relative to the default. The crop comparison measures differences between two individual frames, which is a different quantity. Motion, disocclusion and other scenes need separate quality tests.

[Default quality log](quality.log) · [Shared quality log](shared/quality.log) · [Shared raw runs](shared/)

## Where stochastic reuse could help

Vera currently filters combined color and keeps no light or path reservoirs. The daylight test has one sun and disables the synthetic local lights. A many-light selector has little work to remove here. In a scene with many local lights, test the existing stochastic selector against a bounded set of candidates with temporal and spatial resampling, followed by a visibility query for the chosen light. [ReSTIR DI](https://research.nvidia.com/labs/rtr/publication/bitterli2020spatiotemporal/) describes that resampling approach. [Epic's MegaLights documentation](https://dev.epicgames.com/documentation/en-us/unreal-engine/megalights-in-unreal-engine) describes budgeting direct-light samples and using visibility history to guide them.

For Bistro, share tile dispatch, surface reconstruction, history validation and a per-frame work budget. Keep local-light and diffuse-path weights separate and keep sharp reflection rays independent. Test reuse of a diffuse secondary hit with reconnection, visibility, change-of-measure weighting and rejection at disocclusions. [ReSTIR GI](https://research.nvidia.com/publication/2021-06_restir-gi-path-resampling-real-time-path-tracing) and the [RTXDI integration notes](https://github.com/NVIDIA-RTX/RTXDI/blob/main/Doc/RestirGI.md) describe the additional sampling work. A hypothetical double-buffered 32-byte reservoir at this resolution would occupy about 302 MiB per signal. Measure its bandwidth and validation cost alongside its noise reduction before enabling it.

## Reproduce

Build Vera and prepare the [Bistro pack](../../docs/bistro.md). Run from the repository root with Slang, FFmpeg, CMake, Ninja, Vulkan tools and Python with NumPy available. The paired audit expects the compact NVIDIA path.

```sh
bash results/coherence/bench.sh
python3 results/coherence/compare.py build/coherence/results
bash results/coherence/quality.sh
python3 results/coherence/ray_counts.py
bash results/coherence/shared_probe.sh
```

The benchmark writes new runs under `build/coherence/results`. Instrumentation builds a source copy under `build/coherence/counters`. The shared replay now uses the main build and writes to `build/coherence/shared`. The archived PNGs have matching CSV and log files with the same stems.

Scene credit goes to Amazon Lumberyard, *Amazon Lumberyard Bistro* (2017), via [ORCA](https://developer.nvidia.com/orca/amazon-lumberyard-bistro), [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Vera converts the exterior geometry and textures, changes the lighting and uses custom cameras.
