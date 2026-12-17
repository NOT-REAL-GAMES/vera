# KRU temporal reconstruction

KRU is Vera’s Slang reconstruction pass for world scenes. It supports fixed or jittered sampling, native antialiasing and upscaling. Vera shades the world at the input resolution, reconstructs exposed linear HDR color on the graphics queue, then tone maps to the output resolution. The [original Bistro night comparison](../results/night/kru/README.md) covers all four presets. The [motion update](../results/night/kru-motion/README.md) compares Balanced and Performance during camera pans. The [follow-up study](../results/night/kru-rays/README.md) covers the same approach for Native AA and Quality and tests ray denoising at three presets.

## Presets at 3440 × 1440

| Viewer preset | C API `temporal` | `scale_percent` | Default input | RTX 4080 pass budget |
| --- | ---: | ---: | ---: | ---: |
| `native` (Native AA) | 4 | 100 | 3440 × 1440 | 0.5 ms |
| `quality` | 3 | 75 | 2580 × 1080 | 0.5 ms |
| `balanced` | 2 | 50 | 1720 × 720 | 0.4 ms |
| `performance` (also `fast`) | 1 | 33 | 1147 × 480 | 0.3 ms |
| `off` | 0 | 100 | 3440 × 1440 | Bypass |

The budgets are targets for the reconstruction dispatch. Use `VeraMetrics.reconstruction_ms` for its cost and compare complete matched frames for net savings. Native AA runs KRU at output resolution. **Native performance qualification** uses `--scale 100 --temporal 0` without jitter and keeps those measurements separate.

The viewer selects the input scale from the preset unless you supply `--scale`. The API and `vera-bench` take scale and temporal mode separately. Performance at scale 33 rounds each output dimension to the nearest third. Other scales truncate the specified percentage per axis. Native AA and bypass require 100%. Changing resolution rebuilds the renderer and clears its histories.

## Replaying the same camera

Run these commands from the repository root. For the [Bistro](bistro.md) exterior, the night shortcut enables jitter, all four ray effects at full input rate, ReSTIR DI and Fast ReSTIR GI. The daylight example uses the same café view and explicitly requests jitter. Omit `--jitter` in daylight for a fixed sample pattern.

```sh
build/vera-viewer --scene build/bistro/exterior.vera --rt --night --preset quality
build/vera-viewer --scene build/bistro/exterior.vera --rt --night --preset off
build/vera-viewer --scene build/bistro/exterior.vera --rt --daylight --resident --compact --deferred \
  --width 3440 --height 1440 --eye -12 3.7 5 --target -2.2 3.5 -1.3 --preset quality --jitter
```

For the full night comparison, use the corrected [hedge pack](../results/night/hedge/README.md) and the 427-light rig in `results/night/bistro.lights`. Run timing and capture separately with Python 3.11 or later. Capture uses NumPy and Pillow. FFmpeg with libx264 produces the MP4s. Without FFmpeg the script writes an animated WebP comparison. Allow about 22.2 GiB of temporary space plus room for the encoded output for the default 600-frame route.

```sh
python3 tools/kru_bistro.py perf --out build/kru-night
python3 tools/kru_bistro.py capture --out build/kru-night --scratch build
python3 tools/kru_bistro.py stability --out build/kru-night
```

The [replay script](../tools/kru_bistro.py) checks effect rates, residency and renderer selection. It runs the café and moving camera twice in opposite preset orders after 120 warmup frames per run. The summary reports completion intervals, wall throughput, reconstruction cost and GPU time saved against Native AA. Capture advances the moving camera at 1/120 s and saves every other frame for 60 Hz playback. The detail CSVs compare uncompressed RGB8 crops against Native AA. Temporal error measures the difference between successive frame changes in the two sequences. Both metrics depend on the chosen reference and scene.

For fixed versus jittered samples on the small route, use the same time step and camera track in each run.

```sh
build/vera-bench --scene build/route.vera --frames 600 --warmup 60 --time 10 --step 0.008333333 --scale 50 --temporal 2 --csv fixed.csv
build/vera-bench --scene build/route.vera --frames 600 --warmup 60 --time 10 --step 0.008333333 --scale 50 --temporal 2 --jitter --csv jitter.csv
```

## How the pass works

1. **Lighting.** The surface shaders write pre-exposed linear RGB to RGBA16F. The fourth component stores `2 × round(15 × noise) + reactivity`. KRU reads this metadata at the center texel. Emission, transmission, partial opacity and glossy Fresnel response increase reactivity. In the full-rate night path, direct-light proposal counts and disagreement with the local quad filter estimate noise. GI contributes the relative indirect signal, reservoir support and disagreement with the fresh path. These are confidence heuristics. The general fragment path uses a coarse noise estimate from the enabled effects.
2. **Spatial estimate.** [KRU](../shaders/reconstruct.slang) combines a monotone local plane, a peak correction and a bilinear estimate. Optional jitter shifts the projection through 32 Halton phases in bases 2 and 3. The output grid stays fixed. Quality always fits a depth-weighted 3 × 3 kernel. The other jittered presets spend those extra taps on contrast, reactive pixels and invalid history. Performance has a higher contrast threshold. Newly revealed surfaces use a broader spatial estimate.
3. **Reprojection.** Vera uses the previous unjittered view-projection times the inverse current matrix, evaluated in double precision on the CPU. Object vectors can override the projected location and depth. Offscreen samples, incompatible depths and sky-to-surface changes normally lose history. All four presets can reconstruct history with five filtered cubic taps. With jitter, camera motion and no object-motion image, all four presets use this filter even on validated depth edges moving more than 0.05 output pixels per frame. Repeated bilinear filtering would soften fine features during a pan.
4. **Stationary subpixel coverage.** For identical unjittered camera matrices Vera uses an exact identity transform. With jitter and no object-motion image, it reads the same output texel directly. A depth change caused by alternating foreground and background coverage can retain history when a nearby sample in the current 3 × 3 footprint still matches the previous depth. This stabilizes thin edges. A reset, camera motion or a bound motion image disables this special case.
5. **Coverage during camera motion.** During jittered camera motion without object vectors, a depth mismatch can mean a sample moved from a wire to the wall behind it. KRU estimates where the previous surface would lie along the current viewing ray. To reuse history, that surface must appear in the current 3 × 3 footprint with matching sky or geometry classification, and the two surfaces must move less than 1.2 input pixels relative to each other. KRU limits the weight of recovered history. If the check fails, it relies more on bilinear interpolation of current samples.
6. **Accumulation and output.** Local bounds, luminance disagreement, velocity, reactivity and noise control history clipping and weight. During these pans, KRU refreshes fine detail sooner while allowing more history on noisy surfaces. It dampens isolated brightness spikes by comparing each sample to its neighbors and reprojected history. Fully reactive samples bypass that attenuation. The result and accumulated weight go to the next RGBA16F history. The display image uses `pow(x / (1 + x), 1 / 2.2)` per channel and is stored as RGBA8.

Two alternating histories each hold RGBA16F color and weight plus R32F depth. They use 24 bytes per output pixel before allocation alignment, about 113.4 MiB at 3440 × 1440. ReSTIR reservoirs are separate input-resolution resources. A camera cut, scene revision, light rig or DI mode change, effect-mask change, jitter change or preset change resets color history. Use one renderer per camera and submit frames in order on one queue.

## Ray denoising

The viewer enables `--denoise` with `--night` and any active KRU preset. Use `--no-denoise` for the same reconstruction without ray filtering. The C API flag `VERA_DENOISE_RT` and the benchmark switch `--denoise` are opt-in. They require RT, KRU and a world compatible with [coherent lighting](rendering-pipeline.md). This path currently requires an NVIDIA GPU or an AMD Raphael iGPU (1002:164e), a resident deferred scene and the daylight lighting model, which the night preset also uses. Partial ray masks and reduced-rate frames on the fragment path skip filtering.

ReSTIR selects and reuses light or path samples. A separate [Slang pass](../shaders/denoise.slang) cleans residual variation after full-rate opaque lighting and before glass and KRU. The lighting shader saves the stochastic local light, indirect diffuse lighting with AO and a roughness-weighted share of reflections. It leaves emission, the moon term, sharp reflections and exhaustive local-light reference shading out of the guide. The guide divides out a bounded approximation of base color to preserve texture detail.

Each invocation reads its own HDR pixel and a 3 × 3 neighborhood of the immutable guide. Material, normal and depth determine whether neighbors belong to the same surface. Before weighting by brightness, the shader checks how strongly those neighbors agree that the center is too bright or too dark. Strong agreement with enough surface coverage lets the neighbors repair an isolated spike or dark gap. Matching neighbors along a thin shadow help preserve it. KRU’s noise and reactivity signals control strength.

The shader applies only the lighting difference with the center surface tint restored, keeping the alpha metadata intact. Stationary jittered KRU without object vectors retains more history on denoised diffuse surfaces and rejects isolated spikes sooner. Neither stage adds rays or modifies the ReSTIR reservoirs. The filter reads only the current frame's guide, so it needs no motion vectors itself; skinned actor pixels get their own surface keys and are filtered like static ones, while KRU handles their object motion and history resets. [Sparse daylight RT](rendering-pipeline.md#sparse-daylight-rt) has its own built-in reconstruction and uses the same stationary KRU behavior.

The guide uses 16 bytes per input pixel before alignment. For 3440 × 1440 output that is 75.6 MiB at Native AA, 42.5 MiB at Quality, 18.9 MiB at Balanced and 8.4 MiB at Performance. The benchmark includes guide writes and the spatial filter in `lighting_ms`. The KRU pass alone contributes to `reconstruction_ms`.

## Optional object motion

Use [`vera_render_with_motion`](../include/vera/vera.h) or [`Renderer::render(frame, motion)`](../include/vera/vera.hpp) with temporal reconstruction enabled. Supply a sampled RGBA16F or RGBA32F 2D `VkImageView` at **input resolution**, aligned to the current visible samples. Use RGBA32F for distant surfaces where half-precision Z values near 1 can cause false depth rejections. The view must be in `VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL`. Synchronize the producer before compute sampling, using `VeraFrame.wait_binary` if needed, and retain the image and view until the returned ticket completes.

| Component | Meaning |
| --- | --- |
| XY | Previous minus current **unjittered** normalized UV, including camera motion. UV increases right and down. |
| Z | Expected previous Vulkan depth in [0, 1] for the same surface. |
| W | 1 uses XY and Z, 0 selects camera reprojection, a negative value forces fresh history for a newly visible surface. |

Ordinary `vera_render` uses camera reprojection. The supplied image affects KRU color history only. Vera’s viewer and imported static Bistro pack use camera motion. Packs with actors also generate an internal input-resolution RGBA32F motion image after the visibility pass from the current and previous deformed actor vertex buffers: static pixels write zero for camera reprojection, actor pixels write their previous-minus-current unjittered UV and previous depth, and actor pixels without valid previous coverage write a negative W to force fresh history. Sparse RT ray-site reprojection, night lamp-slot history, ReSTIR GI/DI receiver reprojection and independent AO use the same internal motion image when present. A host-supplied motion image takes precedence over the generated image for KRU. `VERA_ACTOR_MOTION_RESET=1` disables the internal image and restores resetting history every actor-motion frame for A/B comparison. The caller can still supply any independent object motion and flag disocclusions. Reflection and refraction paths can still move differently from their primary surface. Presets adapt local work within a frame, while preset selection and render scale remain explicit. FSR 2 quality parity is unverified.

## Verification

```sh
build/reconstruct-test build/generated/reconstructCS.spv
build/reconstruct-test build/generated/reconstructCS.spv --time
```

The GPU test covers odd sizes, edge clamping, thin lines, a depth reveal, cuts, offscreen rejection, object translation and depth, validity flags and confidence signals. It exercises fixed and jittered samples. At 2× and 3× upscaling, jittered pan tests check that history moves with the camera and survives a nearby depth match with low parallax. A reveal, a camera cut or two input pixels of relative motion must discard that history.

The optional timing mode measures a synthetic stripe with 20 warmup and 100 timed dispatches per mode. It uses 1720 × 720 input for all three upscaling modes and full resolution for Native AA. The Bistro script uses the actual preset dimensions.

The earlier fixed-pose test remains available with `python3 tools/compare_quality.py --out build/image-comparisons`. It compares a stationary route view at four native output sizes, then tests 75%, 50% and 25% raster inputs at 3440 × 1440. Its CSV uses the original 0.5, 1.0 and 2.0 ms experimental thresholds and a single unfiltered reference frame.
