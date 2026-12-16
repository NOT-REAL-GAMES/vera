# Vera daylight and ray queries on Bistro

[Watch the 14-second comparison](lighting.mp4) · [Original measurements](../bistro/README.md) · [Comparison CSV](comparison.csv) · [Implementation](../../docs/lighting.md)

Vera now uses nearby depth and a shadowed radiance probe to estimate the light missing between ray samples. The shaded pavement, scooter and café entrance show the difference. The sky model and exposure are unchanged. The full-rate renderer gained 39–43% in throughput. **It missed the 200 FPS target in every view.**

![Matched café scene with original and updated raster above original and updated adaptive RT](corner-comparison.png)

## How close is the new lighting to full RT?

The reference for each comparison is the **original** full-rate image at the matching camera pose. Numbers are mean absolute differences per 8-bit RGB channel over the entire 3440 × 1440 frame, including the sky. The reference contains Monte Carlo noise and approximations of its own. This measures visual agreement only. Each view links to a comparison of both lighting modes before and after.

| View | Raster before → after | Adaptive RT before → after | New full RT versus original |
| --- | ---: | ---: | ---: |
| [Café corner](corner-comparison.png) | 27.52 → 10.34 | 24.46 → 5.97 | 0.034 |
| [Bookshop](street-comparison.png) | 35.22 → 8.71 | 29.79 → 5.88 | 0.041 |
| [Canopy](canopy-comparison.png) | 17.09 → 9.94 | 13.75 → 5.60 | 0.030 |
| [Street in motion](travel-comparison.png) | 41.76 → 9.75 | 38.28 → 8.28 | 0.042 |

Across the four poses, the average error dropped from 30.40 to 9.68 for raster and from 26.57 to 6.43 for adaptive RT. In the café, the signed brightness bias in RGB values dropped from +26.82 to +2.23 for raster and from +23.91 to +0.64 for adaptive. The canopy is still too bright in places. Thin geometry can lose contact shadows, and camera movement can reveal the single probe's limited coverage.

## Native performance on an RTX 4080

The 99% frame deadlines are 4.167 ms for raster, 8.333 ms for adaptive RT and **5.000 ms for full RT**. The on-time column uses those deadlines. The raw bench logs and their built-in `miss` column use the older 8.333 ms deadline for both RT modes. [The comparison script](compare.py) checks the data and recounts full RT using 5.000 ms.

| View | Native PNG | Previous FPS | Updated FPS | Change | GPU median (ms) | Frame P99 (ms) | On time | Measurements |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| Café corner | [Raster](corner-raster.png) | 434.8 | 408.2 | -6.1% | 2.297 | 3.339 | 100.0% | [Frames](corner-raster.csv) · [Log](corner-raster.log) |
| Café corner | [Adaptive RT](corner-adaptive.png) | 162.9 | 162.3 | -0.4% | 6.132 | 6.985 | 100.0% | [Frames](corner-adaptive.csv) · [Log](corner-adaptive.log) |
| Café corner | [Full RT](corner-rt.png) | 83.9 | 116.4 | +38.7% | 8.478 | 11.669 | 0.0% | [Frames](corner-rt.csv) · [Log](corner-rt.log) |
| Bookshop | [Raster](street-raster.png) | 544.6 | 499.5 | -8.3% | 1.907 | 2.621 | 100.0% | [Frames](street-raster.csv) · [Log](street-raster.log) |
| Bookshop | [Adaptive RT](street-adaptive.png) | 168.4 | 166.0 | -1.4% | 5.973 | 6.763 | 100.0% | [Frames](street-adaptive.csv) · [Log](street-adaptive.log) |
| Bookshop | [Full RT](street-rt.png) | 99.6 | 142.7 | +43.3% | 6.888 | 9.858 | 0.0% | [Frames](street-rt.csv) · [Log](street-rt.log) |
| Canopy | [Raster](canopy-raster.png) | 768.4 | 677.5 | -11.8% | 1.375 | 2.093 | 100.0% | [Frames](canopy-raster.csv) · [Log](canopy-raster.log) |
| Canopy | [Adaptive RT](canopy-adaptive.png) | 170.6 | 166.0 | -2.7% | 5.929 | 6.566 | 100.0% | [Frames](canopy-adaptive.csv) · [Log](canopy-adaptive.log) |
| Canopy | [Full RT](canopy-rt.png) | 99.9 | 143.3 | +43.4% | 6.743 | 11.618 | 0.0% | [Frames](canopy-rt.csv) · [Log](canopy-rt.log) |
| Street in motion | [Raster](travel-raster.png) | 454.4 | 424.6 | -6.6% | 2.302 | 3.165 | 100.0% | [Frames](travel-raster.csv) · [Log](travel-raster.log) |
| Street in motion | [Adaptive RT](travel-adaptive.png) | 156.6 | 158.5 | +1.2% | 6.303 | 7.126 | 100.0% | [Frames](travel-adaptive.csv) · [Log](travel-adaptive.log) |
| Street in motion | [Full RT](travel-rt.png) | 84.4 | 120.4 | +42.7% | 8.262 | 11.992 | 0.0% | [Frames](travel-rt.csv) · [Log](travel-rt.log) |

Every measured raster and adaptive interval met its deadline. The more accurate lighting cost 6–12% of raster throughput. Adaptive RT changed by −2.7% to +1.2%. The full-rate runs sustained 116.4–143.3 FPS. Even their fastest median GPU time was 6.74 ms. Zero of 4,000 measured full-rate intervals finished in 5 ms.

## What changed

- **Raster and adaptive RT.** A Slang pass estimates occlusion, contact shadows and diffuse sky or surface light once per 4 × 4 block. It uses a near depth neighborhood and a distant shadowed cubemap. The lighting shader reconstructs missing values using depth, and fresh rays take precedence. This approximates two distance ranges without a full hierarchy of radiance cascades. It requires deferred rendering or a depth prepass in daylight. The field uses about 2.36 MiB at native resolution.
- **Ray traversal.** Deterministic opaque and cutout triangles occupy separate ranges. Hardware handles solid hits directly. Exact alpha tests and the original ordering for stochastic and transmissive materials are preserved.
- **Ray shading.** A full-rate daylight shader omits material features only when the scene has none of them. A resident cache uses hardware sRGB filtering for eligible base textures and 64 contiguous bytes per triangle for secondary-hit attributes. A fixed full-rate frame can skip the unused probe update. Small interpolation and visibility differences remain in the images.
- **Memory.** Bistro's optional RT cache needs 528 MiB for the image and 172.86 MiB for the triangle records. Reported scene buffers grew from 1,154,348,936 to 1,889,252,744 bytes in RT modes. Ray allocations went from 360,746,752 to 360,419,584 bytes. Frame targets and other Vulkan allocations are separate. Raster keeps the original scene buffer footprint. A small scene budget or incompatible asset falls back to packed buffers. In a [separate full-rate café control](diagnostics/no-cache.log) with a 1200 MiB scene budget, performance was 98.6 FPS with packed buffers and 116.4 FPS with the cache. The two images differed by 0.034 RGB levels on average. The [1,000 control frames](diagnostics/no-cache.csv) kept all four rates at 100%.
- **Remaining cost.** In the [original café profile](diagnostics/mask.log), reflections and diffuse GI each added about 4 ms of lighting when enabled alone. Short tests tracked [shader specialization](diagnostics/simple.log), [geometry partitioning](diagnostics/partition.log), [texture filtering](diagnostics/array.log) and [contiguous hit records](diagnostics/records.log). A separate [diagnostic](diagnostics/traversal.log) replaced secondary-hit shading with a distance value while retaining ray traversal. The whole GPU frame still took 7.02 ms at the median. This diagnostic is excluded from the performance results and the shipped renderer. Grouping ray directions caused visible blotches and was discarded. The next area to investigate is scheduling divergent reflection and GI rays separately while preserving each pixel's samples.

## Method and reproduction

Linux, Ryzen 9 7900X, GeForce RTX 4080, driver 620.73.04, Release build, 16 December 2026. The [Bistro benchmark](../../tools/bistro_bench.sh) used a separate renderer per mode, 240 warmup frames and 1,000 measured frames per view. Three views are static. The fourth follows a 13.28 m camera move. FPS is wall-clock throughput through GPU completion. Frame P99 is the 990th sorted GPU completion interval, including any GPU idle gaps. These are offscreen runs. A single run per case is reported, so small differences can reflect desktop load or clock changes.

Both builds used native 3440 × 1440, scale 100, temporal filtering with jitter, compacted deferred draws and identical camera paths. The full-rate runs used `--rt 15 --fixed`. All 4,000 rows record 100% requested rates for shadows, reflections, AO and GI. Adaptive used the original 120 FPS controller and kept all four effects active. Raster created no ray acceleration structure. Across all 12,000 timed frames there were zero missing pages and zero failed uploads. Screenshots, validation and recording were untimed. The movie uses [matched camera playback](film.cpp) with a faster street move and every fourth native frame encoded at 30 FPS. Its original raster view comes from the archived pre-change recording. Adaptive sample rates in the movie can differ from timed runs because capture includes readback.

After [building the exterior](../../docs/bistro.md), run `tools/bistro_bench.sh` to create fresh measurements under `build/bistro/results`. The [validation log](validation.log) covers 13 tests, all viewer modes, all 16 effect masks, odd dimensions, a 1200 MiB scene budget and both forward paths. All 28 SPIR-V modules passed validation for Vulkan 1.4. The Windows cross-build compiled and linked successfully. GPU testing was limited to Linux. Run `tools/bistro_validate.sh` to repeat the checks with a local validation layer and Xvfb. From the project root, `.deps/assets-venv/bin/python results/radiance/compare.py` checks both archived datasets and prints the comparison CSV. [Still assembly](stills.sh) and [film assembly](film.sh) use FFmpeg.

## Scene credit

[Amazon Lumberyard Bistro](https://developer.nvidia.com/orca/amazon-lumberyard-bistro) by Amazon Lumberyard, 2017, via ORCA, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Vera converted the v5.2 exterior mesh and textures with 2,832,120 triangles, 132 materials and a 1024-pixel texture cap. Vera uses its own daylight, emissive approximations and cameras. [Conversion details](../../docs/bistro.md) · [Source checksum](../bistro/source-sha256.txt) · [Pack checksum](../bistro/pack-sha256.txt)
