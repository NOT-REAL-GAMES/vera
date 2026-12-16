# Fast ReSTIR GI at native 3440 × 1440

These measurements precede the [Fast ReSTIR visibility optimization](../../visibility/README.md). The newer report compares this kernel against the updated one on the same workload.

**Fast mode gained 7.3–10.8% over full ReSTIR GI** in this RTX 4080 comparison. It reduced reservoir storage by 75% and saved 0.36–0.47 ms of median lighting time. Shared AO and GI without resampling was still fastest in every view. That remains the default on eligible hardware.

![Café awning, shared ray on the left, full ReSTIR in the middle and fast ReSTIR on the right](awning.png)

The 480 × 240 crops show shared, full ReSTIR and fast ReSTIR from left to right. [The 14-second replay](fast-gi.mp4) shows full ReSTIR above and fast ReSTIR below. It uses 420 matched camera poses, with each view reduced to 1720 × 720 for playback. The table links to lossless 3440 × 1440 captures.

## Three-way measurement

| Camera | Shared FPS | Full ReSTIR FPS | Fast ReSTIR FPS | Gain over full | Full → fast median lighting ms | Full → fast p99 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Café corner | [168.8](corner-shared.png) | [140.9](corner-restir.png) | [151.8](corner-fast.png) | +7.7% | 5.473 → 5.006 | 9.077 → 8.381 |
| Bookshop | [215.1](street-shared.png) | [173.2](street-restir.png) | [189.8](street-fast.png) | +9.6% | 4.046 → 3.686 | 7.679 → 6.999 |
| Tree canopy | [224.1](canopy-shared.png) | [175.8](canopy-restir.png) | [194.8](canopy-fast.png) | +10.8% | 4.403 → 4.031 | 7.438 → 6.612 |
| Moving street | [175.9](travel-shared.png) | [149.6](travel-restir.png) | [160.5](travel-fast.png) | +7.3% | 4.911 → 4.497 | 8.956 → 8.610 |

The full-rate daylight runs used identical resident geometry, exposure, temporal filtering, jitter and four fixed effect rates. Each warmed up for 240 frames and measured 1,000 offscreen completions. Run order rotated between cameras. The [audit](../compare.py) checks all 12,000 measured frames for full rates, matching modes, memory usage, missing pages and upload errors. Each image has a matching CSV and log with the same stem. [Summary CSV](comparison.csv) reports FPS changes relative to the shared baseline. The gain column above compares the two ReSTIR variants within this new run series. Individual FPS results can vary across runs.

Fast ReSTIR still cost 8.8–13.1% versus the shared path. It removed roughly 35–38% of the extra median lighting time introduced by full resampling, calculated by dividing the time saved by the full variant's cost above shared lighting. The bookshop and canopy met the 99% deadline of 8.33 ms with both ReSTIR variants. At the café and in motion, fast mode reached 984 and 980 of 1,000 frames respectively. None of the twelve runs met the 99% deadline of 5 ms.

## What changed

The [Slang shader](../../../shaders/restir.slang) keeps fresh shared AO and GI rays and independent reflections at every covered pixel. Only the previous-frame reservoir grid is smaller. Each 2 × 2 block rotates one writer. Each pixel reads at most one history candidate around the reprojected coordinate. Lookup jitter reduces visible repetition between adjacent pixels. The shader still checks surface consistency, corrects the sampling weight for the new receiver and validates each reused winner with an alpha-aware visibility ray.

This changes two 3440 × 1440 buffers (302.34 MiB) into two 1720 × 720 buffers (75.59 MiB), saving 226.76 MiB at the same native render size. A single history sample can influence multiple receivers. At edges, fewer candidates survive the validation tests. See [implementation details](../../../docs/rendering-pipeline.md#fast-restir-gi).

### How often did a reused ray need validation?

A [separate diagnostic build](../reuse.py) counted decisions at the café after 96 warmup frames and 15 more frames. Both paths covered 4,863,721 pixels. Of those, full ReSTIR sent 2,440,637 visibility queries to check selected history samples. Fast mode sent 1,629,959, a **33.2% reduction**. After accounting for occlusion, 2,393,759 and 1,596,628 reused samples survived respectively. This is a reduction in additional visibility rays at one pose. The primary shadow, reflection and diffuse work is unchanged. [Raw counters](reuse.csv) include the selected path ages.

## Quality at the café

The [quality test](../quality.cpp) compares full-frame display RGB against a 64-frame mean of the shared renderer. The reference contains residual noise. Temporal RMS measures frame-to-frame changes within each window. Block error uses aligned 8 × 8 means. Values are in RGB8 code units.

| Mode | RMSE after cut | Settled RMSE | Settled temporal RMS | Settled block RMSE |
| --- | ---: | ---: | ---: | ---: |
| Shared | 8.687 | 4.579 | 5.185 | 1.076 |
| Full ReSTIR | 8.550 | 4.366 | 5.002 | 1.059 |
| Fast ReSTIR | 8.553 | 4.459 | 5.075 | 1.086 |

Compared with full ReSTIR, fast mode raised settled RMSE by 2.2% and temporal RMS by 1.5%. It still improved both metrics over shared lighting, with slightly higher block error. The [full quality log](quality.log) also measures agreement with the older independent fragment renderer. These measurements cover a single camera after a cut and after settling. The moving replay is a visual check.

The [short experiments](probes.csv) used 100 warmup frames and 320 timed frames each. The initial quarter-sized history grouped writers by angular stratum. The next version decoupled the writer rotation from ray direction. A small random offset on the previous-frame lookup reduced block error and became the selected version, `cyclejitter`. Two other variants skipped reuse on directly lit or reflective surfaces. Those runs did not establish a consistent advantage, so the selected shader keeps the same eligibility checks across surfaces.

## Reproduce

Build the project, prepare the [Bistro exterior](../../../docs/bistro.md) and run from the repository root.

```sh
tools/bistro_view.sh rt corner --restir-fast
bash results/restir/fast.sh
bash results/restir/quality.sh
bash results/restir/film.sh --fast
python3 results/restir/reuse.py
python3 results/restir/compare.py --fast results/restir/fast
ctest --test-dir build -R restir --output-on-failure
```

The scripts save fresh timings and video under `build/restir/fast`. The audit command checks the archived data. [Validation](validation.log) includes a generated 257 × 137 scene with odd image edges, camera cuts, a mask change and a reservoir budget one byte below the requirement. The optional flag is `VERA_RESTIR_FAST` in the C ABI. Check `vera_full_rate_gi(renderer) == VERA_GI_FAST` for the configured full-rate mode.

Scene credit goes to Amazon Lumberyard, *Amazon Lumberyard Bistro* (2017), via [ORCA](https://developer.nvidia.com/orca/amazon-lumberyard-bistro), [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Vera converts the exterior geometry and textures, changes the lighting and uses custom cameras.
