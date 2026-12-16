# Vera measurements on 16 December 2026

The repository includes the timing tables, replay tools, the [native café still](night/meshlet/Vera-Bistro-Cafe-3440x1440.png), the [KRU motion still](night/kru-motion/motion.png) and the [denoising comparisons](night/kru-rays/README.md). Other image, video and machine log links in the reports refer to local experiment outputs. Scene data and generated packs stay outside Git. See the [Bistro setup](../docs/bistro.md) for conversion instructions.

The RTX 4080 passed the million-triangle baseline. The tuned native scene path passed all 15 raster cases and 11 of 15 ray-traced cases. **The full release gate failed.** The city on the massive pack and the forest on all three packs exceeded their ray-traced deadlines.

The [Amazon Lumberyard Bistro report](bistro/README.md) compares native raster, adaptive ray queries and full-rate ray queries on the real exterior. The [daylight and ray-query update](radiance/README.md) compares that baseline with the new renderer, including matched captures, a fly-through and 5 ms frame counts.

The [full-rate ray scheduling report](coherence/README.md) includes compute and reference paths, ray counts and alpha diagnostics. The [ReSTIR GI report](restir/README.md) compares the current shared-ray default with experimental diffuse path reuse. The [Fast ReSTIR visibility report](visibility/README.md) measures the optimized kernel, including a blocker audit and a slowed comparison.

The [original KRU nighttime comparison](night/kru/README.md) covers Native AA, Quality, Balanced and Performance with synchronized camera motion and [corrected hedge geometry](night/hedge/README.md). The [KRU motion update](night/kru-motion/README.md) measures temporal error, fine edges and frame times before and after changes to Balanced and Performance. The [follow-up motion and ray denoising study](night/kru-rays/README.md) covers Native AA, Quality and Performance with separate measurements of KRU and the filter. Earlier reports retain their original renderer and scene results.

The [meshlet hits and BLAS measurements](night/meshlet/README.md) include the full-resolution café render and paired memory and speed comparisons on the RTX 4080.

The [nighttime Bistro comparison](night/bounce/README.md) adds local lights at diffuse hits and measures Fast ReSTIR GI with ReSTIR DI active in both runs. The [hardware SER experiment](night/ser/README.md) keeps both types of reuse active and checks actual subgroup membership before and after reordering.

## Overlapping foliage at 1280 × 720

The original viewer showed whole-frame times of 5.99 ms near a tree and 1.52 ms on a street. Those screenshots have no saved camera coordinates. The table uses a similar pair of reproducible views from the 41-tile demo. Both have full-rate ray-query shadows, reflections, ambient occlusion and diffuse GI. No scaling or temporal filter was used. Each cell lists median GPU milliseconds in two runs of 360 frames after 120 warmup frames. The path order was reversed on the second run.

| View | Original forward | Updated forward | Updated depth prepass |
| --- | ---: | ---: | ---: |
| Leaves | 5.029 / 4.873 | 4.900 / 4.916 | 1.112 / 1.120 |
| Street | 1.600 / 1.477 | 1.129 / 1.132 | 0.438 / 0.438 |

The depth pass evaluates the cutout and finds the nearest covered surface before expensive shading. The final replay measured 1.118 ms on the leaf close-up including 0.042 ms of visibility and 1.067 ms of lighting. Its RGB8 capture differed from the original at six of 921,600 pixels. Coplanar depth ties can select a later fragment with an equal-depth pass. This test measures the benefit of resolving visibility before shading. It does not isolate the cost of a single alpha lookup.

The optional deferred path originally had a close-range tangent error. Its corrected GPU median was 1.280 ms. Its RGB8 mean absolute error fell from 5.462 to 0.011 levels on the same view. Use the corrected replay for deferred image comparisons. The two-round logs predate the correction.

[Original captures and timing](foliage-before/summary.csv) · [Comparison](foliage/summary.csv) · [Final default replay](foliage/default.txt) · [Corrected deferred replay](foliage/corrected-deferred.txt) · [Pixel differences](foliage/differences.txt)

![Default prepass close-up](foliage/default.png)

## Native grid

The indexed path delivered 6,410, 6,707 and 5,716 FPS for a single mesh. The 1,000 patches delivered 6,726, 6,854 and 6,472 FPS. The benchmark counts completed work on a three-frame queue. All 30 workload and path runs passed at native 3440 × 1440 with 500 warmup and 5,000 measured frames. The separate ID pass verified 1,000,000 visible primitives and 4,953,600 changed depth samples per workload and path.

[All 30 runs](baseline-final.txt) · [Raw timings](baseline.csv.gz) · [Coverage](coverage.txt) · [Calibration](calibration.txt)

## Native scene matrix

The measured build used dynamic rendering, indexed indirect draws with atomic compaction and the depth prepass. The primary matrix has no temporal filtering and no upscaling. The controller may adapt RT sampling. Requested rates stayed at or above 25% for shadow and reflection and 6.25% for AO and GI. This checks submitted rates and the tested tile schedules. The suite does not count actual rays per partially covered tile.

Miss counts include the transition into each segment. A raster segment allows up to 24 late intervals in 2,400. An RT segment allows 12 in 1,200. The bold counts fail. Pooled throughput never overrides a failed segment.

| Texture payload | Mode | Interior | Street | Forest | Aerial | Fast travel | Worst interval |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 2 GiB | Raster | 0 | 2 | 6 | 5 | 1 | 25.49 ms |
| 2 GiB | RT | 0 | 4 | **46** | 8 | 0 | 16.97 ms |
| 64 GiB | Raster | 1 | 2 | 5 | 5 | 0 | 26.58 ms |
| 64 GiB | RT | 0 | 5 | **47** | 7 | 0 | 20.91 ms |
| 256 GiB | Raster | 2 | 2 | 4 | 6 | 0 | 27.40 ms |
| 256 GiB | RT | 0 | **37** | **22** | 9 | 0 | 22.75 ms |

The initial matrix is in [qualification](qualification/summary.csv). Its raster forest deadline was missed 33 times on the small pack. Reusing mapped texture buffers, building the shadow hierarchy on the worker and culling shadow and probe ranges reduced that count to six. The tuned run still contains occasional hitches up to 27.4 ms. The RT profile has sustained lighting spikes and extra costs during residency changes. Neither the [deferred repeat](test-deferred/summary.csv) nor [native denoising repeat](native-filter/summary.csv) passed every environment. The latter uses the final Linux coarse reader. The original and tuned matrices predate that startup optimization.

[All per-environment results and memory peaks](environment-results.csv) · [Tuned summary](tuned/summary.csv) · [Reproduction](../docs/benchmark.md)

## Reconstruction and fixed workload

The fixed street view compared 1920 × 1080, 2560 × 1440, 3440 × 1440 and 3840 × 2160. At 3440 × 1440 the unfiltered native raster median was 0.474 ms. All 18 combinations of input scale, preset and fixed or jittered sampling met their individual dispatch budgets in this test. Whole-frame median savings ranged from 0.007 to 0.276 ms. Small differences may be noise. See [timings and RGB8 image errors](comparison/summary.csv). The reference is a single native frame. These measurements do not establish temporal stability, production quality or parity with FSR 2.

The [Radeon integrated GPU comparison](comparison-amd/summary.csv) uses 10 warmup and 30 measured frames per pose. At 3440 × 1440, native raster and full-rate RT measured 28.59 and 332.47 ms respectively. These short runs are a portability check. They are excluded from RTX 4080 qualification.

## Streaming

The generated profiles have 81, 2,592 and 10,368 tiles. The route visits the first district only. The full packs provide background proxies for the other districts. The 256 GiB pack had 276,579,705,280 bytes including lower levels. A separate cold-file sequential test decoded 138,289,517,328 distinct bytes. Linux reported 138,298,802,176 storage bytes read against 122.70 GiB of physical memory. The decoder sweep took 88.07 seconds and used a peak process RSS of 89,100 KiB. This did not draw frames. Camera-driven runs allow coarse surfaces while waiting for missing detail. Active payload counters exclude driver and transient allocations.

[Storage counters](massive-sweep.csv) · [Sweep details](massive-sweep.txt) · [Pack directory fingerprints](profile-manifest.txt)

The two largest generated packs were removed after testing by request. To reproduce them, use the converter's default seed of 273 and the large or massive profile. The generator needs NumPy for the parallel writer.

## Test conditions

Ubuntu 26.04, Ryzen 9 7900X, GeForce RTX 4080, NVIDIA 620.73.04, Vulkan 1.4, CMake Release, Slang compiled to SPIR-V with optimization level 3. Data lived on the local md127 array. The primary runs used 300 warmup frames, one continuous 50-second simulation lap and no validation. OS caches were allowed to remain warm. The coarse pages of the massive pack were prefetched during the initial matrix. Initial setup and device destruction were outside the timed loop. No external frame pacing, swapchain, screenshot copies or upscaling contributed to the native gates.

[CTest](validation-final.txt) · [SPIR-V checks](spirv-val.txt) · [Viewer smoke test](viewer-check.txt) · [RT masks](masks.log) · [MinGW compilation](windows-build.txt)

The [Bistro at night report](night/README.md) compares fresh sampling and ReSTIR DI with 427 shadow-casting lights, including exhaustive local-light references and a slow-motion crop.
