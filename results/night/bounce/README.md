# Local lights in the Bistro diffuse bounce

**The new lighting is most visible in the bakery window.** Look under the shelves, along the wall and around the bread baskets. Near the café, the red awnings and stone walls pick up warm light. Turning on Fast ReSTIR GI changes the grain more than the brightness. For this renderer I would keep shared GI as the performance default and offer Fast GI for the small stability gain.

![ReSTIR DI before and after adding local lights to the diffuse bounce at the bakery, with absolute difference multiplied by eight](travel-lighting.png)

[Moving camera clip](quality/travel.mp4) · [Café clip](quality/corner.mp4) · [Timing CSV](summary.csv) · [Image measurements](quality/quality.csv) · [Shadow queries](counters.csv)

## Native images

ReSTIR DI and one fresh diffuse ray shared with AO are active in both current modes. Fast GI reuses an additional diffuse path from the previous frame. The native crop shows both modes and the absolute per-channel difference multiplied by 64. The lighting comparison uses the [archived DI build](../gi/README.md) and the current DI build, with the difference amplified eight times. Both difference images use the original RGB8 values and clip at 255.

| Camera | DI | DI + Fast GI | Native crop | Effect of adding local light to GI |
|---|---|---|---|---|
| Café | [3440 × 1440](corner-di.png) | [3440 × 1440](corner-fast.png) | [Awning](corner-detail.png) | [Lighting comparison](corner-lighting.png) |
| Bookshop | [3440 × 1440](street-di.png) | [3440 × 1440](street-fast.png) | [Lantern](street-detail.png) | [Lighting comparison](street-lighting.png) |
| Canopy | [3440 × 1440](canopy-di.png) | [3440 × 1440](canopy-fast.png) | [Tree](canopy-detail.png) | [Lighting comparison](canopy-lighting.png) |
| End of moving route | [3440 × 1440](travel-di.png) | [3440 × 1440](travel-fast.png) | [Bakery](travel-detail.png) | [Lighting comparison](travel-lighting.png) |

## Native throughput and frame times

Linux, GeForce RTX 4080, driver 620.73.04. Resident exterior, 427 shadow-casting lights, compact deferred shading, native jittered reconstruction and all four RT effects fixed at 100%. Each mode runs twice per camera, with 240 warmup and 1,000 measured frames per process. The [second pass](reverse/comparison.csv) reverses both camera and mode order from the [first pass](comparison.csv). The [audit](../aggregate.py) checks hardware, shader path, rig and asset hashes, camera, builds, allocation, coverage and frame counts. All 16,000 measured frames had full residency and zero upload failures.

FPS averages the two offscreen throughput readings. The p99 and budget shares pool 2,000 GPU completion intervals per entry, including gaps between submissions. These exclude presentation and monitor latency.

| View | DI FPS | DI + Fast GI FPS | Change | p99 ms, DI / combined | Within 8.33 ms, DI / combined |
|---|---:|---:|---:|---:|---:|
| Café | 120.40 | 118.70 | −1.4% | 10.85 / 11.02 | 59.00% / 56.50% |
| Bookshop | 150.35 | 150.25 | −0.1% | 8.74 / 8.65 | 96.50% / 97.30% |
| Canopy | 167.60 | 154.80 | −7.6% | 7.83 / 8.65 | 99.70% / 97.85% |
| Moving camera | 130.95 | 128.30 | −2.0% | 9.91 / 11.33 | 77.40% / 72.10% |

The order of the two modes flipped between runs at the café and bookshop. The canopy and moving camera were slower with Fast GI in both passes. Only the canopy with shared GI met the goal of 99% within 8.33 ms. No measured interval met 5 ms. Across the four views, DI with the new bounce was 10.3–17.3% slower than the [earlier DI measurements](../gi/summary.csv). Those builds ran at different times, so this last comparison includes clock and desktop variation. The new shader adds no persistent GPU buffers. Fast GI retains its 75.59 MiB history allocation.

## What the images measure

Across [matched final frames](pixels.csv), adding the local bounce changed the displayed image by a mean absolute 1.81 RGB8 levels per channel at the café, 2.60 at the bookshop, 0.81 under the canopy and 5.20 at the bakery. The bakery changed by more than two levels in at least one channel at 78.7% of pixels. The [comparison script](compare.py) checks matching drivers, frame counts, poses, scene and light rig between builds.

The [untimed quality replay](quality/quality.csv) compares 16 matching frames at each stationary camera, frames 32–47 after a cut. Temporal RMS measures consecutive RGB8 differences after reconstruction, including jitter and other effects. Physical accuracy requires a separate reference. A separate 64-frame DI mean checks consistency with the existing estimator. The raw data include frames 0–7 after the cut.

| View | Mean absolute DI vs combined difference | Temporal RMS, DI / combined | Reduction |
|---|---:|---:|---:|
| Café | 0.420 | 3.578 / 3.541 | 1.02% |
| Bookshop | 0.501 | 3.205 / 3.140 | 2.04% |
| Canopy | 0.284 | 2.871 / 2.828 | 1.50% |

The quarter-speed clips use 240 native crop frames after 96 warmup frames, advancing at a simulated 120 Hz and playing at 30 FPS. The [café](quality/corner-film.csv) is stationary. The [moving view](quality/travel-film.csv) covers the first 240 steps along the 1,000-frame bookshop route. Motion itself affects the latter's temporal RMS. Captures, readbacks and instrumentation run separately from timing.

## Sampling and visibility

The [light grid](../../../src/light_grid.hpp) and [Slang sampler](../../../shaders/direct_lights.slang) use world-space cells with a Walker alias table in each occupied cell. The [recorded rig](grid.csv) produced 81 × 23 × 78 cells at 2 m, with 32,728 occupied. The median occupied cell holds four lamps, the 95th percentile 18 and the maximum 45. These counts weight cells equally. Each list conservatively includes lights overlapping that cell. Attenuation is `max(0, 1 − (distance / radius)⁴)² / (distance² + 0.16)`, with zero value and slope at the radius. Sampling variance can still change between cells.

For primary shading the shader evaluates every lamp up to four. For larger lists it draws four candidates with replacement using 90% luminance and distance weighting at cell center plus 10% uniform probability. The reservoir scores each light at the actual hit with attenuation and surface orientation. DI adds up to three prior reservoirs and traces at most one local shadow ray. A draw needs one table entry and possibly its alias. There is no binary search. A subgroup broadcast of one cell across a boundary could miss lights.

For a diffuse hit, the shader draws **one independent lamp** from that hit's own cell, applies the inverse sampling probability, tests the geometric hemisphere, and traces at most one additional alpha-tested shadow ray. It uses Lambertian scattering with base texture, interpolated normal and scalar metalness. The [pipeline guide](../../../docs/rendering-pipeline.md#local-light-at-the-diffuse-hit) details the approximations. The primary DI history remains separate. The GI reservoir can now carry the local illumination. Reflections retain their previous lighting.

The [counter build](counters.py) measured a single stationary frame per view with DI and shared GI, after 96 warmup and 15 replay frames. The last column counts unobstructed shadow segments.

| View | Additional local shadow rays | Share of surface pixels | Visible |
|---|---:|---:|---:|
| Café | 2,354,734 | 48.4% | 1,422,598 |
| Bookshop | 2,360,956 | 48.8% | 1,402,904 |
| Canopy | 1,606,037 | 38.2% | 913,984 |

The [device and SPIR-V check](ser.txt) shows hardware invocation reordering available on the 4080. Vera uses software direction grouping in an 8 × 4 compute dispatch with inline `VK_KHR_ray_query`. Neither shader invokes hardware SER. Shared GI has five possible ray query sites, and Fast GI has six including path revalidation.

## Experiments

The [one-candidate](pilot-one-comparison.csv) and [two-candidate](pilot-two-comparison.csv) pilots used 280 frames after 100 warmup at the café and bookshop. The second candidate added reservoir work but still allowed a maximum of one secondary shadow query. It reduced settled temporal RMS by less than 0.5% compared to one candidate in all four comparisons and was slower in three. See [one-candidate quality](pilot-one-quality.csv) and [two-candidate quality](pilot-two-quality.csv).

The isolated [neighbor experiment](variant.sh) keeps the two previous-frame offsets and adds two rotating axial neighbors only when the central reprojection fails. A [48-frame lateral dolly](edges.csv) compared both builds against exhaustive primary illumination with identical jitter and shared bounce sampling. The 1,536 × 544 crop includes café furniture and the scooter. A local luma difference of 12 defines an edge. A previous reprojected surface at least 5% closer approximates a newly revealed pixel. Subpixel coverage can also trigger this mask.

Frame-to-frame RMS change of the signed reference error fell from 9.313 to 9.043 on reveals (2.9%) and 5.343 to 5.265 at edges (1.4%). Whole-crop mean absolute error rose from 1.665 to 1.671. [Separate timing](edge-cost.csv) averaged 121.0 and 121.35 FPS across two runs each, a difference smaller than the run-to-run spread. The extra taps remain experimental given the mixed error results and single test path.

## Reproduce

Follow the [Bistro setup](../../../docs/bistro.md) and use a Release build. The two interactive launch commands differ only in Fast GI reuse. F7 switches primary DI.

```sh
export BISTRO_LIGHTS=results/night/bistro.lights
tools/bistro_view.sh night-di corner
tools/bistro_view.sh night-di corner --restir-fast
```

From the checkout with Slang, CMake, Ninja, FFmpeg, NumPy and Pillow available, run the following commands separately from other GPU workloads.

```sh
export BISTRO_RESULTS=build/night/bounce/results
export BISTRO_LIGHTS=results/night/bistro.lights
bash results/night/gi/bench.sh
BISTRO_RESULTS="$BISTRO_RESULTS/reverse" bash results/night/gi/bench.sh travel canopy street corner
BISTRO_COMPARE_GI=1 python3 results/night/aggregate.py "$BISTRO_RESULTS" > "$BISTRO_RESULTS/summary.csv"
bash results/night/gi/details.sh
bash results/night/bounce/lighting.sh
python3 results/night/bounce/compare.py "$BISTRO_RESULTS" > "$BISTRO_RESULTS/pixels.csv"
bash results/night/gi/quality.sh corner street canopy
bash results/night/gi/quality.sh --film corner
BISTRO_CROP=768:640:848:216 bash results/night/gi/quality.sh --film travel
python3 results/night/bounce/counters.py > "$BISTRO_RESULTS/counters.csv"
c++ -std=c++23 -Iinclude -Itools -Isrc results/night/bounce/grid.cpp -o build/night/bounce/grid
build/night/bounce/grid > "$BISTRO_RESULTS/grid.csv"
bash results/night/bounce/variant.sh
bash results/night/bounce/edges.sh build/night/bounce/rotated > "$BISTRO_RESULTS/edges.csv"
bash results/night/bounce/edge-cost.sh > "$BISTRO_RESULTS/edge-cost.csv"
```

Scene by Amazon Lumberyard, [Amazon Lumberyard Bistro, ORCA](https://developer.nvidia.com/orca/amazon-lumberyard-bistro), July 2017, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Vera uses converted exterior geometry and materials, custom lighting and cameras, cropped comparisons and amplified differences.
