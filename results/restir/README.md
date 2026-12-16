# Shared AO and GI versus ReSTIR GI

The [follow-up comparison](fast/README.md) measures a cheaper variant with one reservoir per 2 × 2 block against both of these paths.

**The shared ray is the default on the full-rate NVIDIA compute path.** Adding ReSTIR GI reduced throughput by 9.2–20.2% across four native Bistro views on the RTX 4080. It reduced settled image error and frame-to-frame variation at the café. It remains an opt-in experiment.

![Café awning at native resolution, shared ray on the left and ReSTIR GI on the right](awning.png)

The shared ray is on the left and ReSTIR GI on the right. Each half is a 480 × 240 crop of the corresponding 3440 × 1440 capture. [Watch the 14-second matched replay](restir-gi.mp4) with shared above and ReSTIR below. The replay uses 420 frames, each with two native renders reduced to 1720 × 720 for playback. Recording and image readback are outside the timed runs.

## Frame times

Each row links to two native PNGs. The order in the numeric columns is shared → ReSTIR.

| View | Shared FPS | ReSTIR FPS | Change | Median lighting ms | p99 interval ms | Frames ≤5 ms | Frames ≤8.333 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Café corner | [159.4](corner-shared.png) | [144.8](corner-restir.png) | −9.2% | 4.684 → 5.111 | 8.403 → 8.966 | 0 → 0 | 984 → 961 |
| Bookshop | [219.3](street-shared.png) | [176.8](street-restir.png) | −19.4% | 3.098 → 4.032 | 5.802 → 7.523 | 798 → 1 | 1,000 → 1,000 |
| Tree canopy | [227.4](canopy-shared.png) | [181.5](canopy-restir.png) | −20.2% | 3.361 → 4.389 | 5.922 → 7.364 | 847 → 98 | 1,000 → 1,000 |
| Moving street | [185.4](travel-shared.png) | [153.4](travel-restir.png) | −17.3% | 3.720 → 4.855 | 8.088 → 8.540 | 383 → 0 | 994 → 977 |

Both modes used fixed 100% coverage of shadows, reflections, AO and GI, native filtering, camera jitter and resident geometry. Each offscreen run warmed up for 240 frames and measured 1,000 completions. The script alternated run order across cameras. All 8,000 measured frames had zero missing pages and upload failures. FPS uses wall-clock throughput. GPU lighting time uses timestamps. The p99 is the 990th sorted completion interval. This is one pair per view, so GPU clocks and other desktop activity can affect precise differences.

The shared path exceeded 200 FPS on average in two views. Neither mode reached 990 frames within 5 ms in any view. Three shared runs and two ReSTIR runs met the 99% deadline for 120 FPS. The [earlier independent versus shared experiment](../coherence/README.md#can-ao-and-gi-reuse-one-ray) measured a 0.2–10.0% increase from sharing itself. That was a separate run series.

## Why the extra work costs time

The default uses the first 1.3 m of the diffuse query for AO. This removes one independent query per surface, with some correlation between occlusion and incoming light. Both variants keep a fresh diffuse query, a separate reflection and a sun query where it contributes. The daylight preset has no local lamps, so this experiment targets one-bounce diffuse GI.

[ReSTIR GI in Slang](../../shaders/restir.slang) also reads up to two previous reservoirs, reconnects candidate paths, resamples by importance and writes one new reservoir. A reused winner triggers one alpha-aware visibility query. An occluded winner falls back to the fresh sample. Two 32-byte records per pixel add 317,030,400 bytes (302.34 MiB) at native resolution. No fresh query is saved by enabling ReSTIR in this experiment. The timing difference includes traversal, math and memory traffic together.

The [pipeline notes](../../docs/rendering-pipeline.md#experimental-restir-gi) detail the weighting, limits, history resets and device fallback. Sharp reflections retain independent queries. This implementation does not resample direct lighting.

## Café image quality

The [quality harness](quality.cpp) measures RGB8 display codes over the full image. The reference is the mean of 64 later shared-ray frames, 160–223. It measures agreement with the shared appearance and contains residual noise. Frame 32 is an explicit camera cut from motion. The first window contains frames 32–39 and the settled window contains frames 96–111. Temporal RMS compares consecutive frames within each window. The final two columns measure RMSE of aligned 8 × 8 means and the signed average channel difference.

| Window | Path | Mean absolute error | RMSE | Temporal RMS | Block RMSE | Signed difference |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| After cut | Shared | 5.481 | 8.687 | 7.505 | 2.078 | +0.090 |
| After cut | ReSTIR | 5.354 | 8.550 | 6.910 | 2.098 | +0.160 |
| Settled | Shared | 2.632 | 4.579 | 5.185 | 1.076 | +0.001 |
| Settled | ReSTIR | 2.459 | 4.366 | 5.002 | 1.059 | +0.198 |

The settled ReSTIR estimate reduced RMSE by 4.7% and temporal RMS by 3.5%. Temporal RMS after the cut fell 7.9%, while block error rose slightly. Against the original independent fragment reference the shared and ReSTIR block errors were 1.300 and 1.342 respectively. The choice of reference matters.

The first linear-radiance prototype brightened the settled café by 2.38 codes on average. Shorter history alone left a 2.14-code shift. Switching the importance target to the incremental display response reduced this to 0.29. Retaining 35% of the fresh estimate and adding material validation brought it to 0.20. The controls were tuned on this café view. The method is biased and the results do not establish accuracy across other scenes.

## Replay and audit

Prepare the [Bistro pack](../../docs/bistro.md) and build Vera. Run from the repository root.

```sh
tools/bistro_view.sh rt corner
tools/bistro_view.sh rt corner --restir-gi
bash results/restir/bench.sh
bash results/restir/quality.sh
bash results/restir/film.sh
python3 results/restir/compare.py results/restir
ctest --test-dir build -R restir --output-on-failure
```

The scripts write fresh benchmark captures and video to `build/restir/results`. The audit command above checks the archived data. [Timing summary](comparison.csv), [quality measurements](quality.log) and [validation results](validation.log) are included. Native PNGs have matching CSV and log files with the same stem. A generated room test isolates GI reuse with temporal color filtering off, checks cut and effect changes, and verifies fallback when the budget is one byte short.

Scene credit goes to Amazon Lumberyard, *Amazon Lumberyard Bistro* (2017), via [ORCA](https://developer.nvidia.com/orca/amazon-lumberyard-bistro), [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Vera converts the exterior geometry and textures, changes the lighting and uses custom cameras.
