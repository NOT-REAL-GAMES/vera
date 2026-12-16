# Amazon Lumberyard Bistro exterior · RTX 4080

[Play the matched 14-second fly-through](vera-bistro.mp4) · [Fly the scene and reproduce these tests](../../docs/bistro.md)

On 16 December 2026, Vera completed all four native raster runs inside the 240 FPS deadline and all four adaptive ray runs inside the 120 FPS deadline. At full ray sampling, every measured frame exceeded 8.33 ms. The café shows the strongest difference. Look at the scooter, the shadow from the railing, and the seating under the awning. Adaptive sampling makes those shadows lighter and less distinct.

## Results at 3440 × 1440

Each mode links to its lossless native PNG. The moving run links to its final pose. FPS uses the elapsed time to submit and complete 1,000 frames. Median GPU time covers GPU work inside a frame. P99 uses the 990th sorted completion interval, including any idle time between submissions. The deadlines are 4.167 ms for raster and 8.333 ms for the two ray modes.

| View | Native capture | FPS | Median GPU (ms) | P99 (ms) | On time | Measurements |
| --- | --- | ---: | ---: | ---: | ---: | --- |
| Café corner | [Raster](corner-raster.png) | 434.8 | 2.14 | 3.09 | 100.0% | [Frames](corner-raster.csv) · [Log](corner-raster.log) |
| Café corner | [Full RT](corner-rt.png) | 83.9 | 11.76 | 18.14 | 0.0% | [Frames](corner-rt.csv) · [Log](corner-rt.log) |
| Café corner | [Adaptive RT](corner-adaptive.png) | 162.9 | 6.11 | 7.03 | 100.0% | [Frames](corner-adaptive.csv) · [Log](corner-adaptive.log) |
| Bookshop | [Raster](street-raster.png) | 544.6 | 1.71 | 2.58 | 100.0% | [Frames](street-raster.csv) · [Log](street-raster.log) |
| Bookshop | [Full RT](street-rt.png) | 99.6 | 9.79 | 15.05 | 0.0% | [Frames](street-rt.csv) · [Log](street-rt.log) |
| Bookshop | [Adaptive RT](street-adaptive.png) | 168.4 | 5.93 | 6.75 | 100.0% | [Frames](street-adaptive.csv) · [Log](street-adaptive.log) |
| Canopy | [Raster](canopy-raster.png) | 768.4 | 1.23 | 1.94 | 100.0% | [Frames](canopy-raster.csv) · [Log](canopy-raster.log) |
| Canopy | [Full RT](canopy-rt.png) | 99.9 | 9.70 | 15.56 | 0.0% | [Frames](canopy-rt.csv) · [Log](canopy-rt.log) |
| Canopy | [Adaptive RT](canopy-adaptive.png) | 170.6 | 5.78 | 6.42 | 100.0% | [Frames](canopy-adaptive.csv) · [Log](canopy-adaptive.log) |
| Street in motion | [Raster](travel-raster.png) | 454.4 | 2.11 | 3.31 | 100.0% | [Frames](travel-raster.csv) · [Log](travel-raster.log) |
| Street in motion | [Full RT](travel-rt.png) | 84.4 | 11.66 | 17.14 | 0.0% | [Frames](travel-rt.csv) · [Log](travel-rt.log) |
| Street in motion | [Adaptive RT](travel-adaptive.png) | 156.6 | 6.35 | 7.58 | 100.0% | [Frames](travel-adaptive.csv) · [Log](travel-adaptive.log) |

## What changed with ray tracing

Raster uses a cached sun shadow map and local reflection probe. Full RT uses inline Vulkan ray queries for sunlight visibility, reflections, ambient occlusion and one-bounce diffuse GI at the full per-pixel rate. It can still use a cached shadow map for secondary shading. In the café view, the median combined lighting pass took 9.68 ms at full rate, compared with 0.83 ms for raster. The ray-traced shading pass alone exceeded the entire 120 FPS budget.

Adaptive RT retains all four effects and changes the fraction of pixels receiving fresh samples. The renderer fills the other pixels with its cheaper lighting approximations and applies native temporal filtering. The following are mean requested fractions over the timed frames. Coverage of the scene, shading branches and the presence of sky can affect actual ray counts.

| View | Shadows | Reflections | AO | GI |
| --- | ---: | ---: | ---: | ---: |
| Café corner | 25% | 25% | 6.25% | 6.25% |
| Bookshop | 91.08% | 48.35% | 6.25% | 6.25% |
| Canopy | 72% | 50% | 6.25% | 6.25% |
| Street in motion | 46.70% | 31.90% | 6.25% | 6.25% |

## Test conditions

- Linux, AMD Ryzen 9 7900X, NVIDIA GeForce RTX 4080, driver 620.73.04, Release build. Each workload ran once per mode, with 240 warmup frames followed by 1,000 timed frames. The synthetic five-environment qualification is separate.
- All runs used 100% resolution, native temporal filtering with jitter, deferred shading, indirect compaction, the same outdoor lighting, and a fixed full-detail asset snapshot. The first three views held the camera still. The street move used a common 1/120 second simulation step and passed the 10 m probe refresh threshold.
- Each mode created a fresh renderer. The timed intervals exclude startup, the initial acceleration build, image readback, presentation and video encoding. The static raster process left ray tracing disabled. The real-time viewer uses FIFO presentation and can be refresh-limited.
- All 12,000 samples recorded zero missing pages and zero upload failures. The six finest pages occupied 1,152,313,320 bytes of raw scene data. Reported scene buffers used 1,154,348,936 bytes, plus 360,746,752 bytes of ray allocations with RT enabled. These counters exclude frame targets and other device allocations.
- The PNGs are separate, untimed captures immediately after their runs. [Camera playback](film.cpp) renders both modes at 3440 × 1440 and records every fourth frame. [Encoding](film.sh) scales each view to 1720 × 720 and stacks raster above full RT at 30 FPS. The 14-second edit uses a faster street move than the timed run.
- [Validation log](validation.log) covers all 13 tests and short Vulkan validation runs for the viewer and benchmark. The validation passes used a smaller window and were excluded from the measurements.

## Credits and conversion

[Amazon Lumberyard Bistro](https://developer.nvidia.com/orca/amazon-lumberyard-bistro) by Amazon Lumberyard, 2017, via the Open Research Content Archive, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Vera converted the v5.2 exterior FBX and DDS/TGA textures, preserving 2,832,120 triangles and 132 materials. Textures are capped at 1024 pixels per edge. The captures use Vera daylight, custom cameras and the FBX street pose, uniform emissive approximations and alpha cutouts. The original Falcor lighting setup, HDR environment and interiors were excluded. See [conversion details](../../docs/bistro.md), [source digest](source-sha256.txt) and [pack digest](pack-sha256.txt).
