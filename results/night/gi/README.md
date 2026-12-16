# Fast ReSTIR GI with ReSTIR DI at night

This report records the earlier build where the 427 lights reached primary surfaces only. See [the updated comparison](../bounce/README.md) for the renderer with local lights in the diffuse bounce. Running these commands with the current build includes that change.

**Keep ReSTIR DI with the shared diffuse ray for this scene.** Adding Fast ReSTIR GI cost 5.1–6.7% of throughput and 75.59 MiB of GPU history. The static views showed a 0.26–0.61% reduction in frame-to-frame RGB variation after settling. The difference is hard to see at normal brightness.

![Café awning at native pixel size with ReSTIR DI, with Fast GI added and with the absolute difference amplified 64 times](corner-detail.png)

[Quarter-speed café clip](quality/corner.mp4) · [Timings](summary.csv) · [Image measurements](quality/quality.csv) · [Visibility queries](counters.csv)

## What changed

Both modes trace one fresh diffuse bounce shared with ambient occlusion. Both also keep reflections, moon shadows and **ReSTIR DI** active. The direct-light shader samples the same 427 shadow-casting lights, with at most one local shadow ray per surface pixel. These lights illuminate primary hits only. Secondary hits see the moon, sky and emissive materials. This limits how much indirect lighting can change around the bright lanterns.

[Fast ReSTIR GI](../../../docs/rendering-pipeline.md#fast-restir-gi) adds one reprojected candidate from the previous frame, stored at one record per 2 × 2 block. It reuses diffuse paths and adds up to one visibility query per surface pixel. The bounce count stays the same. The two history buffers add 79,257,600 bytes at this resolution.

## Native captures

The PNGs show matching frames at 3440 × 1440. Each 512 × 448 crop shows DI on the left, DI with Fast GI in the middle and the absolute RGB difference multiplied by 64 on the right. The difference uses the original 8-bit channels and clips at 255. The moving camera capture is the final frame of the route.

| Camera | ReSTIR DI | DI + Fast GI | Native crop |
|---|---|---|---|
| Café | [Full frame](corner-di.png) | [Full frame](corner-fast.png) | [Awning](corner-detail.png) |
| Bookshop | [Full frame](street-di.png) | [Full frame](street-fast.png) | [Lantern](street-detail.png) |
| Canopy | [Full frame](canopy-di.png) | [Full frame](canopy-fast.png) | [Tree](canopy-detail.png) |
| Moving camera | [Full frame](travel-di.png) | [Full frame](travel-fast.png) | [End of route](travel-detail.png) |

## Frame times

Linux, GeForce RTX 4080, native 3440 × 1440, resident Bistro exterior, compact deferred shading, jittered native temporal filtering and all four RT effects fixed at 100%. Each entry averages two offscreen FPS runs. Percentiles and budget shares use all 2,000 GPU completion intervals per mode and view, including idle gaps between submissions. These measurements exclude presentation and display latency.

| View | DI FPS | DI + Fast GI FPS | Change | p99 ms, DI / combined | Within 8.33 ms, DI / combined |
|---|---:|---:|---:|---:|---:|
| Café | 145.55 | 135.85 | −6.7% | 9.27 / 9.98 | 93.55% / 87.80% |
| Bookshop | 176.05 | 167.10 | −5.1% | 7.36 / 7.74 | 100% / 100% |
| Canopy | 186.90 | 174.55 | −6.6% | 7.04 / 7.41 | 100% / 100% |
| Moving camera | 149.25 | 141.15 | −5.4% | 9.28 / 9.36 | 93.85% / 87.60% |

Only the bookshop and canopy met the target of 99% within 8.33 ms in both modes. No view reached 200 FPS on average or delivered 99% within 5 ms. Fast GI was slower in every pair. The moving camera's p99 changed direction between runs, so the small pooled difference there is inconclusive.

The [first run](comparison.csv) alternated mode order between views. The [second run](reverse/comparison.csv) reversed the route order and the order within each pair. A process interruption required repeating the last café pair in the intended order. Each complete process used 240 warmup frames followed by 1,000 measured frames. The [audit](../aggregate.py) checked camera, driver, settings, light and scene hashes, binaries, history allocation and frame coverage. All 16,000 measured frames had full residency and no upload failures.

## Visible differences

The [untimed comparison](quality.cpp) pairs the same jitter phase and frame index. The tables below use the full RGB8 images after native temporal reconstruction. For each static camera, frames 0–7 follow a cut and frames 32–47 measure settled output. The pixel percentage counts positions where any channel differs by more than two levels. Temporal RMS measures the root mean square of consecutive-frame differences, including jitter and the other effects.

| Settled view | Mean absolute difference per channel, out of 255 | Pixels over two levels | Temporal RMS, DI / combined | RMS reduction |
|---|---:|---:|---:|---:|
| Café | 0.227 | 0.385% | 3.458 / 3.449 | 0.26% |
| Bookshop | 0.222 | 0.288% | 3.011 / 3.003 | 0.28% |
| Canopy | 0.209 | 0.326% | 2.750 / 2.733 | 0.61% |

Immediately after a cut, 0.96–1.06% of pixels exceeded two levels across the eight-frame window. A separate DI-only mean of frames 80–143 provides a consistency check in the [raw results](quality/quality.csv). That reference shares the baseline's lighting assumptions and cannot establish physical accuracy. The [café clip](quality/corner.mp4) plays 240 frames at 30 FPS after 96 warmup frames with a 120 Hz simulation step. The [crop measurements](quality/corner-film.csv) precede video compression.

For a repeatability check, the same mode's final frame differed by less than 0.001 levels per channel on average between runs in every view. The two modes differed by 0.281 levels at the end of the moving route. That frame alone cannot establish stability during motion.

## Where the work goes

An [instrumented build](counters.py) recorded one untimed snapshot per static view after 96 warmup and 15 measured frames. It also traced the visibility rays that production skips, without feeding their results back into history. Surface percentages exclude sky.

| View | Reused GI paths per surface pixel | Extra production GI queries | Surfaces queried | History winners skipping validation |
|---|---:|---:|---:|---:|
| Café | 34.0% | 438,263 | 9.0% | 73.6% |
| Bookshop | 39.2% | 494,139 | 10.2% | 74.0% |
| Canopy | 30.0% | 340,514 | 8.1% | 73.2% |

Vera rechecks every reused path written to history. For display-only paths the build allows skipping the check when the predicted change is at most 12/255 per channel before filtering. The extra diagnostic probes found a blocker on skipped paths covering 0.36–0.63% of surface pixels. This is an approximation around occluders. The snapshots describe ray counts only. Throughput uses the production shaders.

## Reproduce

Use the [Bistro setup](../../../docs/bistro.md) and the recorded light rig. Launch the two interactive views separately. F7 changes only DI.

```sh
export BISTRO_LIGHTS=results/night/bistro.lights
tools/bistro_view.sh night-di corner
tools/bistro_view.sh night-di corner --restir-fast
```

Run from the checkout with the Release build, FFmpeg, Slang and NumPy available. The commands below leave the recorded results intact.

```sh
export BISTRO_LIGHTS=results/night/bistro.lights
export BISTRO_RESULTS=build/night/gi/results
bash results/night/gi/bench.sh
BISTRO_RESULTS="$BISTRO_RESULTS/reverse" bash results/night/gi/bench.sh travel canopy street corner
BISTRO_COMPARE_GI=1 python3 results/night/aggregate.py "$BISTRO_RESULTS" > "$BISTRO_RESULTS/summary.csv"
bash results/night/gi/details.sh
bash results/night/gi/quality.sh corner street canopy
bash results/night/gi/quality.sh --film corner
python3 results/night/gi/counters.py > "$BISTRO_RESULTS/counters.csv"
```

Scene by Amazon Lumberyard, [Amazon Lumberyard Bistro, ORCA](https://developer.nvidia.com/orca/amazon-lumberyard-bistro), July 2017, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Vera uses converted exterior geometry and materials, custom lighting and cameras, cropped comparisons and amplified differences.
