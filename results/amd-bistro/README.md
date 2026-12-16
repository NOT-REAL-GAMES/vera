# Bistro daylight on the Ryzen 9 7900X iGPU

The test machine reported AMD Ryzen 9 7900X, RADV RAPHAEL_MENDOCINO, driver 109051907. These measurements cover that iGPU only. The 7900X3D and Steam Deck remain untested with this build.

Unless otherwise specified, runs used resident deferred daylight, compact draws, all four ray effects and jittered KRU Performance at 427 × 267 → 1280 × 800. FPS measures offscreen wall throughput. P99 uses completion intervals after warmup. The deadline is 16.67 ms.

| View | Ray sampling | Warmup | Timed frames | FPS | P99 (ms) | Within budget |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Café | Full-rate fragment reference | 30 | 60 | 9.4 | 108.048 | 0/60 |
| Café | Full-rate compute, shared AO/GI | 30 | 60 | 11.6 | 88.224 | 0/60 |
| Café | Sparse | 60 | 300 | 84.5 | 12.374 | 300/300 |
| Street in motion, run 1 | Sparse | 80 | 600 | 71.2 | 15.445 | 600/600 |
| Street in motion, run 2 | Sparse | 80 | 600 | 71.2 | 15.432 | 600/600 |

[Sparse RT](../../docs/rendering-pipeline.md#sparse-daylight-rt) schedules 86 × 67 sites per frame, about 5.05% of input pixels. Sky and back-facing surfaces can skip queries. The tradeoff is softer fine shadows and reflections. Against full-rate compute, mean absolute RGB error was 7.87 levels at the café and 7.57 in motion on a 0–255 scale, measured from separate 48- and 240-frame captures. The comparison uses identical camera poses and KRU settings.

## Reproduce

Run from the repository root with the [Bistro pack](../../docs/bistro.md) in `build/bistro/`. Replace GPU 1 with the AMD adapter index. Each travel run advances the camera by 1/120 second per frame.

```sh
python3 tools/amd_bistro.py --gpu 1 --label reference --warmup 30 --frames 60 --extra --reference-rt
python3 tools/amd_bistro.py --gpu 1 --label shared --warmup 30 --frames 60
python3 tools/amd_bistro.py --gpu 1 --label sparse --sparse-rt
for run in run1 run2; do
    python3 tools/amd_bistro.py --gpu 1 --label "$run" --sparse-rt --view travel --warmup 80 --frames 600
done
```

The script writes per-frame CSVs, logs and a summary to `build/amd-bistro/`. For the viewer on this dual-GPU Wayland desktop, direct presentation failed when the compositor imported the AMD buffers. The [CPU copy option](../../docs/viewer.md#presentation-and-v-sync) submitted 300 static café frames at 73.3 FPS. The display refresh rate can limit how many reach the panel.

```sh
build/vera-viewer --gpu 1 --scene build/bistro/exterior.vera --sparse-rt --cpu-present --frames 300
```

## Higher sampling density

The same Ryzen 9 7900X iGPU ran both grids offscreen at 1280 × 800 using KRU Performance. The street run uses the benchmark camera path. These results do not predict Steam Deck frame rates.

| Grid | Sites per frame | Café FPS | Street FPS | Street P99 (ms) | Street RGB error | Café luma variation |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 5 × 4 (default) | 5,762 | 85.0 | 71.1 | 16.01 | 7.57 | 2.75 |
| 2 × 4 | 14,338 | 55.5 | 47.4 | 22.71 | 6.75 | 2.28 |

Timing uses 300 café frames after 60 warmup frames and 600 street frames after 80 warmup frames. Quality uses separate, synchronized captures after 48 warmup frames. Street error is mean absolute RGB difference from full-rate compute across 240 frames. Café variation is the mean per-pixel standard deviation of luma over 48 stationary frames. Both metrics use 8-bit levels. The reference itself contains sampling noise.

To repeat the street comparison, run from the repository root. The raw sequences take about 2.75 GiB.

```sh
python3 tools/amd_compare.py --gpu 1 --raw build/grid-test/raw --label full --view travel --warmup 48 --frames 240
for grid in 5x4 2x4; do
    python3 tools/amd_bistro.py --gpu 1 --label grid --sparse-rt "$grid" --view travel --warmup 80 --frames 600
    python3 tools/amd_compare.py --gpu 1 --raw build/grid-test/raw --label grid --reference full --sparse-rt "$grid" --view travel --warmup 48 --frames 240
done
```

## Native cafe alley

This camera approximates the view from the café table toward the blue scooter. The test used a 1280 × 745 drawable, jittered KRU Native AA, daylight, all four ray effects and a resident exterior. Each run measured 120 offscreen frames on the Ryzen 9 7900X iGPU after 24 warmup frames. The scene, camera and input resolution stayed fixed.

| Mode | FPS | Median GPU time | Median visibility | Median lighting | P99 completion |
| --- | ---: | ---: | ---: | ---: | ---: |
| Fixed 2 × 4 | 11.3 | 88.07 ms | 11.86 ms | 73.74 ms | 91.47 ms |
| Fixed 5 × 4 | 19.6 | 50.79 ms | 11.79 ms | 36.71 ms | 52.68 ms |
| Adaptive from 2 × 4, 16.67 ms target | 30.6 | 32.60 ms | 11.78 ms | 18.55 ms | 33.77 ms |

The adaptive run reached the 8 × 8 limit on this iGPU and missed the target. It scheduled 15,040 sites instead of 119,680 per frame. This comparison measures the effect of lowering ray density at native resolution. It does not establish a Steam Deck frame rate.

Run from `build/`, choosing the appropriate GPU index. For fixed sampling, replace `--budget 16.67` with `--fixed`.

```sh
./vera-bench --gpu 1 --scene bistro/exterior.vera --width 1280 --height 745 \
  --temporal 4 --scale 100 --jitter --sparse-rt 2x4 --budget 16.67 \
  --eye -0.000995 2.001956 5.831474 --target -8.581111 2.698304 0.742593 \
  --warmup 24 --frames 120 --csv alley.csv
```

## Close cypress at the arched doorway

The close-up approximates the Steam Deck photo. Measurements below are from the Ryzen 9 7900X iGPU with RADV. Each row compares `e1b5ece` against the default build with alpha gathers and near-first draw ordering. Each run used 24 warmup frames and 120 measured frames. Visibility is the median GPU time for the primary visibility pass. FPS and P99 cover the entire offscreen frame.

| View and output | Visibility before → after | FPS before → after | P99 before → after |
| --- | ---: | ---: | ---: |
| Cypress, 960 × 600 Native AA | 180.83 → 26.23 ms | 5.0 → 19.3 | 224.48 → 57.20 ms |
| Café, 960 × 600 Native AA | 5.12 → 3.88 ms | 46.4 → 49.4 | 23.60 → 20.60 ms |
| Alley, 960 × 600 Native AA | 8.68 → 5.07 ms | 45.2 → 54.7 | 25.57 → 18.72 ms |
| Cypress, 1280 × 800 Performance | 36.88 → 8.40 ms | 21.7 → 56.6 | 52.33 → 19.18 ms |

The adaptive controller reached the 8 × 8 sampling floor in both builds for every timed frame. All four ray effects stayed enabled. No pages were missing and no uploads failed. All four views still missed the 16.67 ms deadline on this iGPU. Ordering added 0.92 MiB to reported scene residency. At 960 × 600, a 1718 MiB scene cap retained the alpha gather with ordinary culling, while 1719 MiB allowed ordering.

Separate Native AA captures moved the cypress and alley cameras 0.35 m along +Z over 32 frames after 12 warmup frames. An instrumented benchmark copied D32 depth alongside RGBA8 output. Depth matched bit for bit across 36,864,000 pixel samples. Mean absolute RGB differences on the 0–255 scale were 0.000049 for the cypress and 0.001175 for the alley. Respectively 18 and 464 pixel samples differed by more than eight levels in any channel.

Run from `build/` with the appropriate GPU index. For KRU Performance use `--width 1280 --height 800 --temporal 1 --scale 33`. For the café substitute `--eye -12 3.7 5 --target -2.2 3.5 -1.3`. The alley uses the camera in the previous section.

```sh
./vera-bench --gpu 1 --scene bistro/exterior.vera --width 960 --height 600 \
  --temporal 4 --scale 100 --jitter --sparse-rt 2x4 --budget 16.67 \
  --eye -15.78757 3.74745 -10.92935 --target -24.9039 4.27057 -15.00597 \
  --warmup 24 --frames 120 --csv cypress.csv
```

## Alpha tiles and meshlet hits

The next comparison uses the same Ryzen 9 7900X iGPU, daylight and adaptive 2 × 4 configuration as the [cypress replay](#close-cypress-at-the-arched-doorway). Each row covers 120 offscreen frames after 24 warmup frames. The baseline is `955b1b2`, which already uses near-first draws and alpha gathers. All four effects remained enabled. No pages were missing and no uploads failed.

| View and output | Median visibility before → after | FPS before → after | P99 before → after | New frames within 16.67 ms |
| --- | ---: | ---: | ---: | ---: |
| Cypress, 960 × 600 Native AA | 26.23 → 2.73 ms | 19.3 → 37.3 | 57.20 → 28.97 ms | 0/120 |
| 0.67 m closer, 960 × 600 Native AA | 10.43 → 2.46 ms | 30.9 → 45.2 | 34.44 → 22.99 ms | 0/120 |
| Café, 960 × 600 Native AA | 3.88 → 2.06 ms | 49.4 → 53.7 | 20.60 → 20.42 ms | 0/120 |
| Alley, 960 × 600 Native AA | 5.07 → 2.04 ms | 54.7 → 63.7 | 18.72 → 15.95 ms | 120/120 |
| Cypress, 1280 × 800 Performance | 8.40 → 1.16 ms | 56.6 → 69.6 | 19.18 → 15.11 ms | 120/120 |

The native runs used the same 8 × 8 sampling floor throughout. At 1280 × 800 with KRU Performance the controller increased sampling from 1.61% to 4.07% of input pixels. For the closer pose use `--eye -16.4 3.78 -11.20` with the original target.

The following runs isolate the two optimizations at the original native cypress view. Use the [profile switches](../../docs/experiments.md#sparse-visibility-on-amd-integrated-gpus) before the replay command.

| Configuration | Median visibility | Median lighting | FPS |
| --- | ---: | ---: | ---: |
| Previous build | 26.23 ms | 23.66 ms | 19.3 |
| Meshlet hits and BLAS compaction only | 26.28 ms | 21.78 ms | 20.0 |
| Alpha tiles only | 2.73 ms | 23.68 ms | 35.7 |
| Both | 2.73 ms | 22.43 ms | 37.3 |

The alpha cache saved most of the frame time. The lighting improvement varied by view. Median lighting in the alley rose from 11.74 to 12.19 ms. The alpha table and R8 layers added 12.20 MiB after upload. Compaction saved 112.07 MiB in acceleration structures, for a net reduction of about 100 MiB in steady-state scene and acceleration storage. The upload buffer and overlapping BLAS allocations temporarily require more memory. With a 1719 MiB scene budget Vera skipped the alpha cache and kept meshlet hits active.

Three separate 32-frame Native AA captures followed 12 warmup frames each. The cypress approach used `--dolly -0.61 0.035 -0.27`. The lateral cypress and alley moves used `--dolly 0 0 0.35`. All 55,296,000 D32 depth samples matched the previous build bit for bit. Mean absolute RGB differences on the 0–255 scale were 0.000010, 0.000024 and 0.001704 respectively. The largest channel differences were 3, 14 and 35. These results cover the local iGPU. Steam Deck performance needs a separate measurement.

## Filling gaps in sparse lighting

Compared with `724879c`, the [sparse resolve](../../docs/rendering-pipeline.md#sparse-daylight-rt) fills weakly sampled surfaces using the existing raster visibility and shadow map. The [full-rate filter](../../docs/reconstruction.md#ray-denoising) repairs isolated bright and dark speckles. Both get longer history on steady jittered views. No ray counts, render scales or acceleration structures changed.

### Image checks

The RTX 4080 captured 32 frames after 36 warmup frames at 1280 × 800 with jittered KRU Performance. The reference used the previous build with full-rate RT, denoising and jittered Native AA at the same output resolution. It still has sampling noise. The night rows use 427 lights, ReSTIR DI and Fast GI with denoising enabled on both builds.

| View | Stationary luma deviation before → after | Moving RGB error before → after | Frame-to-frame error before → after |
| --- | ---: | ---: | ---: |
| Café 2 × 4 | 2.24 → 1.20 | 8.49 → 8.03 | 6.61 → 6.06 |
| Café 5 × 4 | 2.64 → 1.28 | — | — |
| Café 8 × 8 | 2.97 → 1.56 | 10.44 → 9.69 | 7.01 → 6.52 |
| Alley 8 × 8 | 2.74 → 1.40 | — | — |
| Cypress approach 8 × 8 | — | 10.31 → 7.98 | 9.80 → 8.28 |
| Café at night, full rate | 1.19 → 1.06 | 3.86 → 3.82 | 3.59 → 3.56 |

The [image metrics](../../tools/amd_compare.py) use uncompressed 8-bit levels. Stationary deviation averages the temporal standard deviation of luma per pixel. Moving error is mean absolute RGB difference from the matching reference frame. Frame-to-frame error measures the mean absolute change in that signed difference. Lower is better. The railing shadow beside the scooter holds together better. Some fine foliage and chair edges still break up at the lowest density.

On the Ryzen iGPU, a separate 960 × 600 Native AA cypress approach compared adaptive sparse RT to full-rate RT on that same GPU. Over 32 frames after 32 warmup frames, moving RGB error fell from 8.46 to 6.98 and frame-to-frame error fell from 8.61 to 7.27. The leaves look a little darker and softer. Mean luma fell from 59.52 to 57.48.

### Offscreen timing

Each build ran twice in opposite order with separate timed and capture runs. The Ryzen 9 7900X iGPU ran 48 warmup and 144 timed frames per run. The RTX 4080 ran 100 warmup and 480 timed frames. FPS uses the reciprocal of the pooled mean completion interval. GPU time uses the median device duration and P99 uses completion intervals. No missing pages or failed uploads were reported.

| GPU and scene | FPS before → after | GPU ms before → after | P99 ms before → after |
| --- | ---: | ---: | ---: |
| Ryzen, 1280 × 800 Performance, café 5 × 4 | 88.7 → 88.0 | 11.240 → 11.277 | 11.72 → 13.20 |
| Ryzen, 1280 × 800 Performance, café pan 8 × 8 | 110.6 → 110.5 | 8.971 → 8.990 | 9.86 → 9.89 |
| Ryzen, 960 × 600 Native AA, cypress approach adaptive | 40.1 → 40.5 | 25.387 → 25.109 | 28.41 → 27.24 |
| RTX 4080, 3440 × 1440 Performance, café pan at night | 670.0 → 667.6 | 1.390 → 1.391 | 2.26 → 2.27 |

The cypress replay stayed at the 8 × 8 floor and missed 16.67 ms throughout. Both Performance runs on the iGPU stayed under 16.67 ms. These small average timing differences can vary between runs. Steam Deck timings require a separate device run.

For the café use the pose above with `--dolly 0 0 0.90` for the pan. Use the cypress pose above with `--dolly -0.61 0.035 -0.27` for the approach. The 8 × 8 stress test uses `--sparse-rt 2x4 --budget 0.1` to force the coarsest grid during warmup. The native cypress uses the normal 16.67 ms budget. For night replace sparse sampling with `--fixed --rt 15 --daylight --resident --deferred --compact --lights bistro/night.lights --restir-di --restir-fast --denoise`. Use `--video-raw` in place of `--csv` for separate image checks.

## Sparse lighting in motion

The baseline is `a146e99`. Newly visible sites could spread one bright ray across a whole cell, especially along the edge of the screen during a turn. The [updated trace shader](../../shaders/sparse.slang) uses an occlusion-aware estimate wherever history is weak and limits the contribution of a sudden bright hit. Ray counts and KRU settings stay fixed between builds.

### Camera shake and strafing

Each capture used 48 warmup and 48 measured frames. The [yaw replay](../../docs/benchmark.md#close-up-foliage-and-open-street) swings 14° to either side every 16 frames. The [analysis](../../tools/sparse_motion.py) averages each 8 × 8 tile of output pixels, then compares the changes in red minus green and blue minus green. The reported chroma change is the average of the two absolute differences in 8-bit levels. This measures the final picture, including sampling and reconstruction.

| Repeated view, same pose one cycle apart | Mean chroma change before → after | P99 before → after |
| --- | ---: | ---: |
| Ryzen iGPU, café, Native AA | 1.66 → 0.68 | 10.36 → 3.43 |
| RTX 4080, café, Native AA | 1.66 → 0.68 | 10.36 → 3.45 |
| RTX 4080, alley, Native AA | 1.98 → 0.73 | 10.99 → 3.32 |
| RTX 4080, café, Performance 2 × 4 | 1.68 → 0.81 | 10.81 → 4.60 |

Native AA runs used 960 × 600 output at the 8 × 8 sampling floor. As above, the RTX stress runs forced the floor with a 0.1 ms budget. Performance used 1280 × 800 output. For lateral moves there is no repeating pose. The table below measures adjacent frame changes after subtracting a matching full-rate, denoised Native AA replay from the baseline build. The reference still contains stochastic noise. Both builds ran on the RTX 4080 with Native AA and the same sparse grid.

| Sideways move | Mean chroma change before → after | Mean absolute RGB error before → after |
| --- | ---: | ---: |
| Café, 0.90 m | 0.44 → 0.33 | 7.02 → 7.52 |
| Alley, 0.90 m | 1.29 → 0.90 | 6.94 → 7.79 |
| Cypress, 0.42 m | 1.13 → 0.86 | 7.21 → 6.91 |

The café and alley were steadier but slightly less accurate against full-rate shading. Some indirect color is muted on newly revealed surfaces. Use the earlier poses with `--dolly 0 0 0.90` for the café and alley or `--dolly 0 0 0.42` for the cypress.

### Ryzen 9 7900X iGPU timing

Each build ran two passes in reverse order, each with 48 warmup and 144 timed frames. The native runs used the adaptive 2 × 4 profile with a 16.67 ms target. Both builds remained at the 8 × 8 floor throughout the measured intervals. The Performance run used fixed 5 × 4. No pages were missing or uploads failed.

| Replay | Offscreen FPS before → after | Median GPU ms before → after | P99 interval ms before → after |
| --- | ---: | ---: | ---: |
| Café shake, 960 × 600 Native AA | 52.6 → 53.0 | 18.79 → 18.69 | 20.82 → 20.55 |
| Cypress strafe, 960 × 600 Native AA | 38.2 → 38.0 | 26.06 → 26.24 | 28.33 → 27.43 |
| Alley strafe, 1280 × 800 Performance | 95.5 → 95.3 | 10.44 → 10.45 | 11.10 → 11.18 |

The two native stress tests still missed the 60 FPS target. Steam Deck timings need a separate measurement.
