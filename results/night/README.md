# Amazon Lumberyard Bistro at night

This report isolates primary direct-light reuse in the earlier renderer. The current build also evaluates a shadowed local lamp at the diffuse hit. See [the updated night captures and timings](bounce/README.md).

Vera renders 427 finite-range, shadow-casting point lights in the exterior. The clearest difference is on the wall below the bookshop lantern. **F7** switches the two sampling methods at the same pose when launched with `tools/bistro_view.sh night-di street`.

![Café at night in Vera with ReSTIR DI](cafe.png)

[Native café with DI](corner-di.png) · [Native café without DI](corner-base.png) · [Quarter-speed bookshop clip](quality/street.mp4) · [Performance](summary.csv) · [Matched reference errors](quality/quality.csv) · [Ray counts](counters.csv)

For the separate test with ReSTIR DI enabled throughout, see [adding Fast ReSTIR GI at night](gi/README.md).

## Visual comparison

These are same-frame 512 × 448 crops at native resolution. The left panel uses fresh candidates alone. The middle panel adds ReSTIR DI. The right panel evaluates every contributing local light. The reference retains the same sampled GI and reflections. It isolates direct lighting and does not represent a fully converged path tracer.

![Native bookshop crop with the two estimators and exhaustive direct lighting](quality/street-detail.png)

| Camera | DI off | DI on | All local lights | Detail |
|---|---|---|---|---|
| Café | [Full frame](quality/corner-base-settled.png) | [Full frame](quality/corner-di-settled.png) | [Reference](quality/corner-reference-settled.png) | [Awning](quality/corner-detail.png) |
| Bookshop | [Full frame](quality/street-base-settled.png) | [Full frame](quality/street-di-settled.png) | [Reference](quality/street-reference-settled.png) | [Lantern](quality/street-detail.png) |
| Canopy | [Full frame](quality/canopy-base-settled.png) | [Full frame](quality/canopy-di-settled.png) | [Reference](quality/canopy-reference-settled.png) | [Tree](quality/canopy-detail.png) |
| End of moving route | [Full frame](travel-base.png) | [Full frame](travel-di.png) | — | [Comparison](travel-pair.png) |

## Performance

Linux, RTX 4080, native 3440 × 1440, resident exterior, deferred compact hits, jittered native temporal preset, all four RT effects fixed at 100%. The [initial run](comparison.csv) and [reverse run](reverse/comparison.csv) alternate estimator order at each view. Each measurement uses a fresh process, 240 warmup frames and 1,000 measured frames. The [audit](aggregate.py) compares executable, renderer, pack and light hashes, camera, allocation and per-frame coverage. Across 16,000 measured frames there were no missing pages or upload failures.

FPS is the arithmetic mean of two offscreen throughput measurements. The p99 and budget rates use 2,000 GPU completion intervals per view and mode. Intervals include idle gaps between submissions. Captures and diagnostics run outside the timings. Desktop activity and clock variation can shift results.

| View | FPS off | FPS on | p99 off / on | Within 8.33 ms off / on |
|---|---:|---:|---:|---:|
| Café | 143.50 | 143.20 | 8.94 / 8.98 ms | 92.6% / 94.7% |
| Bookshop | 172.75 | 177.15 | 7.65 / 7.61 ms | 99.95% / 99.95% |
| Canopy | 188.10 | 186.95 | 7.21 / 6.98 ms | 100% / 100% |
| Moving camera | 150.70 | 148.30 | 9.24 / 10.36 ms | 93.4% / 93.2% |

Mean FPS differed by −1.6% to +2.5% across views. Only the bookshop and canopy met the 120 FPS goal of 99% within 8.33 ms. No view averaged 200 FPS or met the 5 ms target. The moving camera had a worse pooled p99 with DI. That effect varied with run order, from 8.67 ms to 10.57 ms with DI, so two runs cannot establish a consistent latency change.

## Where the difference comes from

Both sampled modes use the same 3D grid, up to four fresh candidates, one local visibility ray at most, alpha-tested blockers, a 2 × 2 edge-aware local-light filter and the original temporal reconstruction. The selector favors nearby bright lights with good surface orientation. DI also samples the reprojected pixel and two nearby pixels from the previous frame, with rejection across depth, material and normal changes. The winner gets a new visibility test at the current surface. The shared AO/GI ray and independent reflection run in both modes. The light list affects primary direct lighting. Secondary shading uses moonlight, sky and existing emissive materials.

[Separate GPU diagnostics](counters.csv) replayed 96 warmup frames and 15 frames at each static camera. The table counts the last frame before spatial filtering. A selected source can be visible to some pixels and occluded at others. All 427 lights are eligible across the scene. Only the sources affecting a given view incur queries there.

| View | Unique sources tested off / on | Local rays off / on | Rays reaching the light off / on | DI winners from history |
|---|---:|---:|---:|---:|
| Café | 283 / 280 | 4.43M / 4.61M | 63.4% / 75.4% | 51.7% |
| Bookshop | 166 / 164 | 4.23M / 4.66M | 58.8% / 73.6% | 54.1% |
| Canopy | 59 / 59 | 2.74M / 2.84M | 60.7% / 68.2% | 43.7% |

The same upper bound on rays permits different actual counts. Reuse can supply a useful light even when the fresh candidates all have zero contribution. Two 16-byte DI histories cost 151.17 MiB at native resolution. The **F7** toggle keeps the buffers allocated. A separate launch without DI omits them.

## Error and stability

The [quality capture](quality/quality.csv) compares matched RGB8 frame indices after an explicit camera cut. The settled window covers frames 32–47. The log also reports the first eight frames. RMS error compares the entire filtered image to the exhaustive local-light reference. Temporal error measures how much consecutive frame changes differ from the reference changes.

| View | RMS error off / on | Reduction | Temporal error off / on | Pixels over 8 levels off / on |
|---|---:|---:|---:|---:|
| Café | 4.883 / 4.314 | 11.6% | 2.582 / 2.067 | 11.75% / 9.55% |
| Bookshop | 5.984 / 3.803 | 36.5% | 2.957 / 1.818 | 12.64% / 6.43% |
| Canopy | 3.389 / 3.065 | 9.6% | 1.799 / 1.498 | 7.09% / 5.89% |

The [video](quality/street.mp4) uses a native 848 × 448 crop, 96 warmup frames and 240 recorded frames at a simulated 120 Hz played at 30 Hz. The lower panels show absolute frame-to-frame change multiplied by eight. The [uncompressed crop statistics](quality/street-film.csv) show RMS change falling from 6.438 to 4.445, down 31.0%. This includes projection jitter and noise from other effects. The sampled images still show grain and run about 1–2 RGB8 levels darker on average than the reference. Occlusion feedback, neighboring samples, spatial filtering and the display transform can bias the result.

## Reproduce

Build Vera and [prepare the exterior](../../docs/bistro.md). The scripts use Bash, Slang, Ninja, Python with NumPy, C++23 and FFmpeg with drawtext and libx264. Either copy [the archived list](bistro.lights) to `build/bistro/night.lights` or regenerate it. Run the timed passes alone before the diagnostics.

```sh
.deps/assets-venv/bin/python tools/bistro_lights.py build/bistro/exterior.npz build/bistro/night.lights
bash results/night/bench.sh
BISTRO_RESULTS=build/night/results/reverse bash results/night/bench.sh travel canopy street corner
python3 results/night/aggregate.py
bash results/night/quality.sh corner street canopy
BISTRO_CROP=848:448:774:218 bash results/night/quality.sh --film street
bash results/night/crops.sh
python3 results/night/counters.py
tools/bistro_view.sh night-di street
```

The default destination is `build/night/results`. Audit the published numbers with `python3 results/night/aggregate.py results/night`. The [pipeline notes](../../docs/lighting.md#clustered-night-lighting) detail the API, estimator and hardware limits. [Linux tests and Vulkan checks](validation.log) cover odd extents, light replacement, disabling and restoring reuse, a singleton against exhaustive lighting, empty lists, the spatial grid and the viewer. Windows x64 was cross-compiled and linked only.

The [Amazon Lumberyard Bistro](https://developer.nvidia.com/orca/amazon-lumberyard-bistro) exterior is from Amazon Lumberyard (2017) via ORCA, licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Vera converted its geometry and materials. The [custom night rig](../../tools/bistro_lights.py) uses fixture positions and geometry-derived accent lights. Colors, powers, radii, moonlight, cameras and crops are custom to these renders.
