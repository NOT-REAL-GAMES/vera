# Hardware SER on the RTX 4080 at night

**Keep the fused compute path as the default.** Hardware shader execution reordering (SER) grouped work successfully. The split pipeline with hit-pattern reordering lost throughput in all four views. No measured completion interval reached 5 ms.

[Paired results](report.csv) · [First order](summary.csv) · [Reverse order](reverse/summary.csv) · [Subgroup measurements](lanes.csv) · [Compiled modules](shaders.csv) · [Regression suite](ctest.log)

## Native 3440 × 1440

Linux, GeForce RTX 4080, driver 620.73.04, Slang 2026.14.1 and a Release build. The resident Bistro exterior uses [427 local lights](../bistro.lights), compact deferred rendering, ReSTIR DI, Fast ReSTIR GI and a local light sample at eligible diffuse hits. All four RT effects run at fixed 100% rates. AO shares the fresh diffuse ray. Jittered temporal filtering runs at native resolution. The [lighting guide](../../../docs/rendering-pipeline.md) explains the sampling and alpha tests.

Each entry averages two offscreen throughput readings with opposite camera and mode order. Each process ran 240 warmup frames and 1,000 measured frames. The p99 column pools 2,000 GPU completion intervals per mode, including gaps between submissions. Presentation, input and display latency are outside the benchmark. The 24,000 measured frames had full residency and zero upload failures.

| View | Compute FPS | Raygen FPS, SER off | Hit-pattern SER FPS | SER vs compute | p99 ms, compute / raygen / SER |
|---|---:|---:|---:|---:|---:|
| Café | 123.00 | 113.95 | 103.75 | −15.7% | 10.93 / 11.58 / 12.38 |
| Bookshop | 143.70 | 134.55 | 124.90 | −13.1% | 9.29 / 9.55 / 10.40 |
| Canopy | 155.65 | 141.30 | 132.85 | −14.6% | 8.20 / 8.73 / 9.45 |
| Moving camera | 122.85 | 115.00 | 109.60 | −10.8% | 11.59 / 11.54 / 12.07 |

The 200 FPS budget requires at least 99% of frames within 5 ms. In this four-view run the fastest view needs a 1.28 ms reduction in median total GPU time and 3.20 ms off the p99 completion interval. The canopy on compute was the only result with at least 99% of intervals within the original 8.33 ms budget.

## Where the time went

| Median lighting time in ms | Compute | Raygen, SER off | Hit-pattern SER | Added by split | Added by SER |
|---|---:|---:|---:|---:|---:|
| Café | 6.234 | 6.861 | 7.967 | 0.628 | 1.106 |
| Bookshop | 5.342 | 5.895 | 6.331 | 0.553 | 0.437 |
| Canopy | 5.442 | 6.175 | 6.652 | 0.732 | 0.478 |
| Moving camera | 6.107 | 6.838 | 7.207 | 0.731 | 0.368 |

The default shader uses inline ray queries and an 8 × 4 workgroup for the primary DI filter. The [NV reorder instruction](https://github.khronos.org/SPIRV-Registry/extensions/NV/SPV_NV_shader_invocation_reorder.html) requires ray generation. The split path runs DI in compute, stores linear RGB32, issues a barrier, then reconstructs the primary surface again in ray generation. It adds 59,443,200 bytes of lighting scratch and a 95-byte shader binding table allocation. The same workload and buffer allocation apply to the no-reorder raygen control.

The SER column measures the extra elapsed time of the reordered shader including any changes in scheduling, code generation and memory locality. It cannot identify the instruction's isolated latency. The two closest-hit queries use inline coverage tests and the same small hit shader functions across materials. Grouping by hit status happens **after** traversal. The remaining shader still performs spatial history lookups and can choose different bounce lights. [NVIDIA's live-state analysis](https://developer.nvidia.com/blog/path-tracing-optimization-in-indiana-jones-shader-execution-reordering-and-live-state-reductions/) gives one possible explanation for an expensive reorder. This run did not measure physical register spills or cache counters.

## Checking that SER ran

The device reported hardware reorder capability. Vera enabled the KHR ray-tracing pipeline and NV invocation-reorder extensions, checked their features and dispatched a single ray-generation shader. All [compiled modules](shaders.csv) passed SPIR-V validation. The control has no reorder site. Each hint variant has one. All split variants have one static query site in DI and five in raygen, matching the six sites in compute. Dynamic execution depends on the path.

A [separate probe](lanes.py) kept the lighting code and used subgroup ballots before and after each reorder. Every invocation took its original group's first active pixel ID across the instruction. A post-reorder group containing different original IDs proves regrouping. The table reports the percentage of invocations that ended in such groups and the mean number of active lanes with the same hint, including the measuring lane. The results weight each invocation equally. This probe changes shader state and uses host-visible scratch. It is excluded from all throughput measurements.

| Café reorder key | Lanes matching before → after | Mixed origins after | What the key measures |
|---|---:|---:|---|
| Raygen control | 20.87 → 20.87 | 0.00% | Joint reflection and GI hit status |
| Direction | 11.87 → 31.61 | 97.44% | Reflection octant before traversal |
| Material | 6.83 → 31.51 | 99.86% | GI material modulo 16, plus miss |
| Bounce | 3.02 → 30.25 | 99.96% | Low five light ID bits before the secondary shadow |
| Validation | 26.52 → 31.94 | 92.35% | Need for a GI visibility query |
| Hits | 20.87 → 31.90 | 84.36% | Joint reflection and GI hit status |
| Stratum | 8.00 → 31.73 | 98.89% | Angular sample before primary material reconstruction |
| Surface | 24.46 → 31.95 | 81.46% | GI miss, simple base texture or other material |

Of the 4,863,721 café surface invocations, 2,356,758 reached the bounce reorder. Their mean active lane count increased from 18.09 to 31.97. The overall frame still took longer in the bounce variant. The control kept its original groups throughout. These observations establish that the driver can and did regroup invocations in the instrumented Bistro shaders.

## Placement experiments

The [first café sweep](sweep/report.csv) used two opposite orders, each with 96 warmup and 300 measured frames per mode. Compute reached 120.10 FPS, plain raygen 111.60, hit status 106.75, bounce light 105.70, reflection direction 104.90, material 103.00 and validation 102.55. Hit status advanced to the four-view benchmark.

The [follow-up](followup/report.csv) addressed two placement issues. First, sorting before primary reconstruction keeps fewer values across the reorder. Second, a GI material key has limited value if the shader immediately shades a different reflection. The surface variant finishes reflection shading, folds its contribution into the base and only then sorts the pending GI work by its actual branch. Both variants preserve the sample pattern and ray counts.

| Short paired run | Compute FPS | Raygen FPS | Hit-pattern FPS | Early stratum FPS | GI surface FPS |
|---|---:|---:|---:|---:|---:|
| Café | 122.00 | 116.55 | 107.50 | 105.45 | 108.75 |
| Canopy | 153.65 | 144.00 | 134.75 | — | 143.55 |

These follow-up runs used the same 96 warmup and 300 measured frames per order. Compare within each row. Throughput varied across runs, and the two highest SER results at the café were only 1.25 FPS apart.

The [longer canopy repeat](canopy/report.csv) used 240 warmup and 1,000 measured frames in both orders. The surface variant won against plain raygen in the first order and lost in reverse. Median lighting improved by 0.059 ms against raygen while p99 frame time rose by 0.353 ms. With two runs there is no clear throughput improvement. Compute won both orders and remained 40.95 FPS short of 200 on average.

| Canopy mode | First / reverse FPS | Mean FPS | Median lighting ms | p99 interval ms | Within 5 ms |
|---|---:|---:|---:|---:|---:|
| [Compute](canopy/canopy-compute.png) | 159.1 / 159.0 | 159.05 | 5.143 | 8.194 | 0% |
| [Raygen, SER off](canopy/canopy-raygen.png) | 144.6 / 144.8 | 144.70 | 5.786 | 8.676 | 0% |
| [GI surface SER](canopy/canopy-surface.png) | 145.6 / 142.5 | 144.05 | 5.726 | 9.029 | 0% |

The surface capture differed from compute by a mean of 0.152 RGB8 levels per channel and from plain raygen by 0.041. Compared with plain raygen, 0.042% of pixels changed by more than two levels in any channel. The largest single-channel change was 31 levels.

A separate [single-pass prototype](fused-pilot.csv) used subgroup shuffles to find matching DI peers and recomputed unavailable neighbors. One short café run yielded 121.1 FPS compute, 94.0 FPS fused raygen and 81.3 FPS fused SER. That prototype also produced larger discrepancies at image edges in the test room and was discarded. It is excluded from the paired results.

## Follow-up on the compute renderer

An isolated [compute-only comparison](compute/comparison.csv) used the same native café view, fixed sampling and light rig. Each process ran 90 warmup and 320 measured frames in [forward](compute/first) and [reverse](compute/reverse) order. All 3,840 measured frames had full residency and no upload failures. The experimental build selected a different Slang module at setup. The filenames and summary identify that module. The benchmark log identifies the common compute path.

| Variant | Mean FPS |
|---|---:|
| Original, both queries before either hit is shaded | 123.40 |
| Shade reflection before tracing diffuse | 116.35 |
| Finish diffuse and secondary shadow before tracing reflection | 123.20 |
| Gather four shadow depths in one instruction per hit | 119.60 |
| Shade reflection early and gather depths | 119.00 |
| Reload the selected lamp center for shadow segments | 117.05 |

The diffuse-first order came closest and alternated with the baseline between runs. None showed a repeatable gain. These shaders remain outside the library. The normal compute shader matches its pre-experiment SPIR-V hash.

## Image checks

Each link opens an unscaled RGB8 capture from the first run. Captures use an extra untimed frame. MAE is the mean absolute per-channel difference on a 0–255 scale. The last column counts pixels with a difference greater than two levels in any channel.

| View | Compute | Raygen | Hit-pattern SER | MAE vs compute / raygen | >2 vs compute / raygen |
|---|---|---|---|---:|---:|
| Café | [PNG](corner-compute.png) | [PNG](corner-raygen.png) | [PNG](corner-hits.png) | 0.154 / 0.039 | 0.481% / 0.068% |
| Bookshop | [PNG](street-compute.png) | [PNG](street-raygen.png) | [PNG](street-hits.png) | 0.206 / 0.067 | 0.573% / 0.110% |
| Canopy | [PNG](canopy-compute.png) | [PNG](canopy-raygen.png) | [PNG](canopy-hits.png) | 0.152 / 0.041 | 0.291% / 0.042% |
| Bakery at end of route | [PNG](travel-compute.png) | [PNG](travel-raygen.png) | [PNG](travel-hits.png) | 0.182 / 0.036 | 1.648% / 0.258% |

Most pixels were close, with some larger local differences. The largest single-channel difference from compute was 147 levels in the moving capture. A single pair of frames cannot establish equal temporal quality. In a [two-frame history inspection](room.csv) at 257 × 137, all 35,209 DI records per frame were bit-identical across compute and the four checked raygen paths. The maximum GI clip-depth delta was 1.43 × 10⁻⁶. No fresh GI record changed hit versus miss on frame zero. One of 8,901 changed after reuse on frame one. Differences already occur in the no-SER control.

The [room test](../../../tests/restir_di.cpp) checks 12 frames per mode including cuts, light edits and odd image edges. On reset it allows a one-level per-channel difference. On history frames it allows at most 0.1% of pixels outside that tolerance. Every frame must stay within 0.01 mean absolute RGB8 error in this synthetic scene. These thresholds apply only to the room.

### Matched frames across all three paths

**Keep compute as the default.** The three paths have the same features, ray counts, alpha coverage rules and reconstruction settings. Their RGB8 values can differ. In the [untimed replay](parity.cpp), every depth sample matched across all three paths. The two comparisons with compute averaged about 0.12 levels of absolute color difference on the 0–255 scale.

| Pair | Mean absolute difference per channel | Pixels differing by >2 levels | Pixels differing by >8 levels |
|---|---:|---:|---:|
| Raygen vs compute | 0.1223 | 0.2628% | 0.0073% |
| GI surface SER vs compute | 0.1223 | 0.2629% | 0.0073% |
| GI surface SER vs raygen | 0.0347 | 0.0459% | 0.0011% |

The [summary by view](parity-summary.csv) pools [144 matched frames per path](parity.csv) at native 3440 × 1440 with 427 lights, ReSTIR DI and Fast GI. After 32 warmup frames per view, the test records 32 stationary frames each under the canopy, at the bookshop and at the café, then 48 frames during a 0.9 m lateral move at the café. All three renderers use the same opt-in build. The SER variant uses the revised GI surface hint. Percentages count pixel samples with any channel over the threshold. During the move, 0.106% of pixel samples differed from compute by more than two levels for either raygen path. A rare single-channel difference reached 154 levels. The averages describe these views only.

To repeat after building the opt-in library below, run from the project root on a machine with space for three resident copies of the scene.

```sh
bin=build/ser/enabled
g++ -std=c++23 -O3 -Iinclude -Itools results/night/ser/parity.cpp -L"$bin" -lvera -o "$bin/parity"
LD_LIBRARY_PATH="$bin" "$bin/parity" > "$bin/parity.csv"
```

## Reproduce

SER is opt-in at build time and at runtime. The [default test suite](ctest-default.log) and [opt-in tests](ctest-enabled.log) passed. Build with Slang and prepare the [Bistro exterior](../../../docs/bistro.md). The benchmark scripts need Python 3.11+, NumPy, Pillow and FFmpeg. The diagnostic build also uses Ninja, spirv-val and spirv-dis. Use separate output directories for different builds and sweep lengths.

```sh
bin=build/ser/enabled
cmake -S . -B "$bin" -G Ninja -DCMAKE_BUILD_TYPE=Release -DVERA_SER=ON -DVERA_TEST_SER=ON -DVERA_VIEWER=OFF
cmake --build "$bin" --target vera-bench vera-di-test
VERA_TEST_VALIDATE=1 VK_LAYER_VALIDATE_SYNC=1 ctest --test-dir "$bin" -R restir-ser --output-on-failure
scripts=results/night/ser
out=build/ser/replay
python3 -B "$scripts/bench.py" --bench "$bin/vera-bench" --out "$out" --modes compute raygen hits
python3 -B "$scripts/bench.py" --bench "$bin/vera-bench" --out "$out/reverse" --reverse --modes compute raygen hits
python3 -B "$scripts/report.py" "$out" > "$out/report.csv"
python3 -B "$scripts/lanes.py" > "$out/lanes.csv"
```

To sweep all seven hints and both controls, replace `--modes compute raygen hits` in each run with `--views corner --warmup 96 --frames 300` and choose a new output directory. The [driver](bench.py) checks camera, device, mode, rate, residency and build identities. The [report](report.py) recomputes paired metrics from raw frames. Full-view testing and the initial sweep used the original five-hint build. The follow-up added two variants. All common SPIR-V modules were verified byte for byte in both measured libraries. For the longer canopy check, run the same paired commands with `--views canopy --modes compute raygen surface` in a fresh directory.

Scene adapted from [Amazon Lumberyard Bistro, ORCA](https://developer.nvidia.com/orca/amazon-lumberyard-bistro), Amazon Lumberyard, July 2017, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). The night light rig and rendering are Vera's.
