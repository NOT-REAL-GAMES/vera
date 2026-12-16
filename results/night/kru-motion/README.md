# KRU in motion at night

On the RTX 4080, the revised Balanced and Performance filters reduced **full-frame temporal error by 8.2% and 14.0%**, respectively. Median reconstruction cost increased by 0.017 ms and 0.027 ms. All 4,800 measured frames with the updated filters completed within 5 ms.

[Compare the uncompressed still](motion.png) at 2.5 seconds. Each panel shows a 960 × 540 crop at output pixel size. Watch the upper windows, lamp posts and railing on the right. Performance retains more of the window frames. Some thin wires still fade against the building. The five-second, 60 Hz clip `motion.mp4` is a local output of the replay below.

![Before on the left and after on the right. Balanced above Performance.](motion.png)

## What changed

Jitter can move a sample from a wire onto the wall behind it. During a pan, KRU now looks for the previous surface in the current 3 × 3 neighborhood and checks whether the two surfaces move together. It can reuse a limited amount of history when their relative motion stays below 1.2 input pixels. A cut, an offscreen location or a failed coverage test discards that history.

The [Slang pass](../../../shaders/reconstruct.slang) also uses five filtered taps to preserve detail through repeated reprojection, refreshes fine structure sooner and suppresses isolated lighting spikes. It reuses the existing color and depth histories. These changes apply to jittered camera motion on Balanced and Performance upscaling. Stationary shots, fixed sampling, supplied object motion, Quality and Native AA retain their previous filtering rules. See the [algorithm and reset conditions](../../../docs/reconstruction.md#how-the-pass-works).

## Full-frame image comparison

Vera rendered [Amazon Lumberyard Bistro](../../../docs/bistro.md) at night at 3440 × 1440 output with 427 lights, ReSTIR DI, Fast ReSTIR GI and all four ray effects at full input rate. Balanced used 1720 × 720 and Performance used 1147 × 480 in both builds. The scene was resident. The camera followed the same five-second path at 120 simulation steps per second. We compared every other frame against the same Native AA sequence, giving 300 uncompressed RGB8 frames per variant.

| Preset | Mean absolute error | Temporal error | Edge error | Large temporal errors |
| --- | ---: | ---: | ---: | ---: |
| Balanced | 3.47 → 3.28 | 4.66 → 4.28 | 16.47 → 14.08 | 2.45% → 1.74% |
| Performance | 4.34 → 3.79 | 5.51 → 4.74 | 20.45 → 16.20 | 3.41% → 2.23% |

Temporal error is mean absolute error in signed frame-to-frame RGB changes. The last column counts the fraction of channel samples whose change differs by more than 24 levels. Edge error measures both endpoints of horizontal and vertical pairs where the same reference channel changes by more than 15 levels. Lower values indicate a closer match. Native AA itself contains stochastic lighting noise. These measurements cover camera motion in one static scene. They cannot establish quality on independently animated objects or exclude ghosting in every view.

[Full frame](full/motion.csv) · [Displayed crop](motion.csv) · [Windows](windows/motion.csv) · [Foliage](foliage/motion.csv) · [Capture logs](captures/)

## Offscreen performance

Four trials per build and preset used 120 warmup frames followed by 600 timed frames. Trial order reversed on alternate passes. The timing runs excluded readback, encoding and presentation. Every timed frame reported all four ray effects at rate 1, no missing pages and no upload failures.

| Preset | Build | Wall FPS | Median GPU frame ms | Median KRU ms | P99 interval ms | Frames ≤ 5 ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Balanced | Before | 404.7 | 2.205 | 0.253 | 4.59 | 2,392 / 2,400 |
| Balanced | After | 425.8 | 2.224 | 0.270 | 3.38 | 2,400 / 2,400 |
| Performance | Before | 657.7 | 1.335 | 0.215 | 2.59 | 2,400 / 2,400 |
| Performance | After | 669.2 | 1.381 | 0.242 | 2.35 | 2,400 / 2,400 |

Wall FPS fluctuated substantially across trials, including a 528–733 FPS range on the original Performance build. The higher aggregate throughput is inconclusive. Median whole-frame GPU work increased about 0.9% on Balanced and 3.4% on Performance. P99 includes gaps between frame completions. Per-stage timestamps include synchronization and scheduling delays.

[Summary](summary.csv) · [Individual runs](runs.csv) · [Per-frame data and commands](raw/)

## Windowed presentation

A separate [Wayland viewer check](present/) used 750 presentation submissions at the night café with Performance, requesting 3440 × 1372. FIFO averaged 235.4 submissions/s, mailbox 497.3 and immediate 618.5. These checks used a development build during filter tuning. The presentation code was the same in all three runs. A subsequent [validation run](present/validate.log) used the final Balanced build. Display refresh limits how many complete frames reach the panel. See [V-Sync controls and fallback order](../../../docs/viewer.md#presentation-and-v-sync).

## Replay from a checkout

Prepare the [Bistro exterior pack](../../../docs/bistro.md) at `build/bistro/exterior.vera`. Build the [original shader](baseline.slang) in a separate directory. The capture needs about 28 GiB of scratch space. The review tool uses NumPy, Pillow and FFmpeg with libx264.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target vera-bench
before=$(mktemp -d)
git archive HEAD | tar -x -C "$before"
cp results/night/kru-motion/baseline.slang "$before/shaders/reconstruct.slang"
cmake -S "$before" -B "$before/build" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$before/build" --target vera-bench
out=build/kru-review
raw="$out/frames"
python3 tools/kru_motion_trials.py perf --before "$before/build" --pairs 4 --out "$out"
python3 tools/kru_motion_trials.py capture --before "$before/build" --raw "$raw" --out "$out"
python3 tools/kru_motion_review.py --raw "$raw" --out "$out"
python3 tools/kru_motion_review.py --raw "$raw" --out "$out/full" --metrics-only --crop 0 0 3440 1440
python3 tools/kru_motion_review.py --raw "$raw" --out "$out/windows" --metrics-only --crop 1020 176 640 650
python3 tools/kru_motion_review.py --raw "$raw" --out "$out/foliage" --metrics-only --crop 2710 356 480 610
```

The [GPU regression test](../../../tests/reconstruct.cpp) checks jittered 2× and 3× pans, camera cuts, reveals, nearby edge coverage and rejection under two input pixels of relative motion. The original shader fails the nearby coverage test. The updated shader passes both scales.
