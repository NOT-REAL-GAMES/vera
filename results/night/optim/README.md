# Bistro at night on the GeForce RTX 4080

The selected full-rate compute path combines **subgroup direct-light filtering, hardware-filtered primary alpha and four-state opacity micromaps**. It keeps 427 local lights, ReSTIR DI, Fast ReSTIR GI, reflections, directional shadows and local indirect lighting. AO continues to share the fresh diffuse ray. Each frame renders at 3440 × 1440 with native temporal filtering and jitter.

## Final paired results

| Camera | Control FPS | Optimized FPS | Gain | Control P99 | Optimized P99 | Optimized frames ≤5 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Café | 122.1 | 138.4 | +13.3% | 10.51 ms | 9.30 ms | 0.00% |
| Bookshop | 148.9 | 164.1 | +10.2% | 8.59 ms | 7.78 ms | 0.00% |
| Canopy | 158.4 | 178.4 | +12.6% | 8.10 ms | 7.43 ms | 0.37% |
| Moving camera | 128.5 | 143.5 | +11.7% | 10.63 ms | 9.39 ms | 0.00% |

The optimized build was faster in **12 of 12 paired measurements**. No camera reached 200 FPS or the 99% frame-time target.

[Per-run results](paired/summary.csv) · [All completion intervals pooled by view](paired/pooled.csv) · [Build and replay instructions](../../../docs/experiments.md)

Linux, RTX 4080, driver 620.73.04, Slang, Release. Each measurement receives 240 warmup frames and 1,000 timed frames with full residency. Each camera runs three pairs in alternating order. Both variants use compute. FPS is 1,000 divided by mean frame interval in milliseconds. P99 uses the nearest-rank value of all 3,000 completion intervals per view and variant. This includes submission gaps and excludes presentation and input latency. The target requires 99% at or below 5 ms in **each** camera. No frames are removed.

## Compare the images

[Normal speed](motion/shuffle+omm+alpha-1x.mp4) · [Quarter speed](motion/shuffle+omm+alpha-quarter.mp4) · [Native control](motion/corner-base.png) · [Native optimized](motion/corner-shuffle+omm+alpha.png) · [16× absolute difference](motion/corner-shuffle+omm+alpha-diff16.png)

The [fixed-rate comparison](motion/shuffle+omm+alpha-summary.csv) covers 293 matched RGB8 and D32 readbacks. It includes five camera resets, three stationary views, a close pan and a moving-camera sequence. The videos fit two views side by side, while metrics use full-resolution readbacks before video compression.

| Largest per-view error | Repeat control | Selected full rate | All adaptive experiments |
| --- | ---: | ---: | ---: |
| Mean absolute RGB8 error | 0.000830 | 0.000842 | 0.077476 |
| Pixels differing by more than 8 in any channel | 0.001296% | 0.001474% | 0.004785% |
| Depth mismatches | 0 | 0 | 0 |
| Increase in temporal edge RMS | 0.00026% | 0.00114% | 0% |

Rare pixel differences reach 153 levels in both the [repeat control](motion/control-summary.csv) and the selected comparison. Treat the image as statistically equivalent in these tests. Frame comparisons are not bit-exact. The adaptive limits were 0.5 RGB8 levels of mean error, 0.1% of pixels above 8, 2% growth in temporal edge RMS and identical depth. The edge mask uses the reference depth discontinuities and disocclusions. See [per-frame data](motion/shuffle+omm+alpha-frames.csv).

## What changed the cost

- The [short café screen](cafe/pooled.csv) favored the subgroup filter. The driver reports 92 registers and zero shared bytes in this kernel, compared with 94 registers and 1,024 bytes in the [control](stats.csv). Driver statistics were gathered separately from timing. They do not measure achieved occupancy.
- [Canopy screening](foliage/pooled.csv) put micromaps at 177.2 FPS versus 162.1 for the control. The [ray counters](counters.csv) and [micromap counters](omm-counts.csv) show 13.02 million versus 11.59 million candidate callbacks per frame there. The benefit depends on ray distribution. In the café, the corresponding counts were 6.43 and 6.13 million. AS allocations including scratch grew from 360,419,584 to 437,055,232 bytes, about 73.1 MiB.
- Hardware alpha filtering reduced [bookshop visibility time](street/pooled.csv) from 1.027 to 0.624 ms and canopy visibility from 0.500 to 0.398 ms. The geometry screen also measured remapping, compressed visibility vertices and hierarchical occlusion. Their gains varied by view.
- Pre-resolved light aliases, blocked history skips, lean candidates, early GI rejection, deferred metadata, zero-throughput elision, compact materials, cutout prefix and dictionary layouts and narrower barriers remain optional. Small differences in these 80-warmup, 320-frame screens are inconclusive. The [initial two-view lighting screen](lighting/summary.csv) predates the final control rebuild.
- Reconstructing rough reflections, suppressing low-impact bounce shadows and sharing directional visibility all passed the [combined motion limits](motion/rough+moon+bounce-summary.csv). Together they skipped about 508,000 reflection, 397,000 bounce and 385,000 directional queries per café frame in the [instrumented replay](adaptive-counts.csv). The combined café screen fell from 125.5 to 101.2 FPS. The extra surface checks, communication and alternate GI evaluation outweighed the saved rays on this test. [Adaptive replay](motion/rough+moon+bounce-quarter.mp4)
- A [paired timestamp test](queries/summary.csv) measured 119.84 FPS with eight timestamps and 120.22 with two. The recurring slow-frame component near 30 Hz remained in both modes. A [separate clock and utilization trace](pacing/gpu.csv) was collected on the live desktop. The cause is unresolved. These runs did not interrupt desktop applications or isolate the display.

## Clustered geometry

A separate [meshoptimizer and Vulkan experiment](cluster.md) built conventional and clustered BLAS objects on the same GPU. Protected quantization on a shared grid preserved shared positions. The 256-triangle case used 54.25 MiB including its primitive table, versus 82.64 MiB for the compact conventional BLAS. This **34.35% memory reduction** applies to those structures only. The production renderer still uses ordinary KHR triangle acceleration structures. The clustered device test did not evaluate traversal FPS or image quality.

[Default tests](default-tests.log) · [All experimental features](full-tests.log) · [Odd-resolution validation](validation.log) · [Windows cross-build](windows-build.log)
