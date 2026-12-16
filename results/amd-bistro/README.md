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
