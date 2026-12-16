# Bistro at night · Meshlet hits on the RTX 4080

[Full-resolution café PNG](Vera-Bistro-Cafe-3440x1440.png) · [Scene credit and conversion notes](Vera-Bistro-Cafe-credit.txt)

**BLAS compaction is enabled by default.** Vera uses a single conventional KHR bottom-level acceleration structure (BLAS) and spatially ordered cutout hits on the eligible Linux RTX 4080 night profile. The simpler inline shader uses the instance custom index plus the primitive index for alpha candidates. The existing shader handles other layouts. The 2,544,926 opaque triangles keep their IDs, and the 287,194 cutouts form 11,770 meshlets. Raster indices and full-precision ray positions are unchanged. The [default SPIR-V](shaders.sha256) matches the previously tested combined shader byte for byte.

The [clean paired test](#smaller-single-blas) measured 165.2 FPS with 82.29 MiB of resident ray allocations, down from 264.77 MiB without compaction. A [separate launch with no environment overrides](shipped-build.csv) confirmed the transition to 82.29 MiB on frame 6. [Disabling compaction](disabled-build.csv) kept 264.77 MiB.

## Can a mixed BLAS match uncompacted KHR?

In this run the shorter mixed shader used 42.02 MiB less ray memory than KHR without compaction and lost 12.4% of its throughput. Both mixed versions lost all eight pairings against KHR without compaction. The difference between the two mixed versions was under 1% in aggregate. Splitting the same triangles into two ordinary KHR structures saved more memory than either mixed version, with a 6.7% throughput cost. All three alternatives remain opt-in.

| Layout | FPS | P99 ms | Frames ≤5 ms | Lighting ms, mean | Resident ray MiB |
|---|---:|---:|---:|---:|---:|
| KHR meshlet hits, no compaction | 167.4 | 8.66 | 14.75% | 5.07 | 264.77 |
| Mixed, original | 147.8 | 10.07 | 0.07% | 5.87 | 222.75 |
| Mixed, shorter shader | 146.7 | 10.51 | 0.10% | 5.92 | 222.75 |
| Split KHR | 156.2 | 9.25 | 15.07% | 5.52 | 192.47 |

| Camera | Uncompacted FPS | Mixed FPS | Short mixed FPS | Split KHR FPS |
|---|---:|---:|---:|---:|
| Café | 146.7 | 127.9 | 127.6 | 137.3 |
| Bookshop | 173.2 | 157.8 | 159.2 | 160.2 |
| Canopy | 198.6 | 171.1 | 166.3 | 192.1 |
| Moving camera | 159.5 | 141.8 | 140.1 | 145.3 |

[All frames pooled](overview.csv) · [Per-camera data](paired/pooled.csv) · [All 32 runs](paired/summary.csv)

The mixed variants keep opaque triangles in KHR geometry. Cutouts use NV hardware clusters, a protected 0.061 mm position grid and four-state opacity micromaps. The original version already used direct cluster-relative candidate indices. In the new version, each cluster stores its first hit-record index minus one. Adding one to the [ordinary hit sentinel](https://github.khronos.org/SPIRV-Registry/extensions/NV/SPV_NV_cluster_acceleration_structure.html) gives zero with unsigned arithmetic. This removes the committed instance lookup. The result still needs cluster IDs. The measurements do not isolate the driver's traversal cost.

## Smaller single BLAS

The next comparison uses the same Release binary for both configurations. Only the runtime compaction setting changes. The control was remeasured separately to account for changes in clocks and desktop activity. A first attempt overlapped an interactive viewer and was discarded. All eight pairs below were rerun with the viewer closed.

| Layout | FPS | P99 ms | Frames ≤5 ms | Lighting ms, mean | Resident ray MiB |
|---|---:|---:|---:|---:|---:|
| Uncompacted | 160.6 | 8.90 | 15.95% | 5.30 | 264.77 |
| Compacted (default) | 165.2 | 8.94 | 16.90% | 5.14 | 82.29 |

| Camera | Uncompacted FPS | Compacted FPS |
|---|---:|---:|
| Café | 134.8 | 140.0 |
| Bookshop | 163.3 | 173.1 |
| Canopy | 199.3 | 204.7 |
| Moving camera | 157.7 | 156.3 |

[Compaction totals](compaction/overview.csv) · [Per-camera data](compaction/pooled.csv) · [All 16 runs](compaction/summary.csv)

Compaction reduced steady-state ray allocations by 68.9%. Average throughput was 2.9% higher and six of eight matched runs were faster. P99 was 0.04 ms higher and the moving-camera average fell 0.9%. In the second café pair both variants slowed substantially. The sample supports a memory benefit at similar throughput. More repetitions would be needed to establish a consistent speedup.

Vera queries the compacted BLAS size while building the first frame. Once that submission finishes, Vera can allocate a destination, copy the BLAS and build a replacement top-level structure. Older submissions retain the original pair until the replacement ticket completes. The first build still needs its full allocation, both structures briefly coexist and the switch adds work to a frame. A failed replacement allocation retains the original pair.

## Memory accounting

These figures cover tracked Vulkan allocations for ray tracing, including host-visible uploads. They exclude scene buffers, hit-record caches, frame targets and other GPU memory. The resident scene resources in the separate `vram` counter remained constant at 2,040,547,512 bytes. The [earlier measurements](../cluster/README.md) retained build inputs. Vera now releases scratch, instance uploads, temporary indices, micromap inputs and cluster build buffers after normal timeline completion.

| Layout | First frame MiB | Peak recorded MiB | Resident MiB |
|---|---:|---:|---:|
| [Uncompacted](disabled-build.csv) | 420.10 | 420.10 | 264.77 |
| [Mixed](clasmix-build.csv) | 284.72 | 284.72 | 222.75 |
| [Short mixed](clasfast-build.csv) | 284.72 | 284.72 | 222.75 |
| [Split KHR](shuffle+alpha+hitorder+hitsplit+omm-build.csv) | 249.00 | 249.00 | 192.47 |
| [Compacted (default)](shipped-build.csv) | 420.52 | 420.52 | 82.29 |

Reclaiming build-only buffers alone saved 155.32 MiB (37.0%) on the uncompacted path relative to its first frame, without changing the acceleration structure used for traversal. The measured compacted path still had the same initial build requirement within 1 MiB.

Each memory run starts without warmup and records 12 frames under Vulkan validation. The linked CSVs include the transition as the three in-flight slots turn over. The benchmark timing runs exclude validation, readback and startup.

## Image checks

Every comparison uses uncompacted KHR meshlet hits as the reference. Each replay covers 293 frames at 3440 × 1440 with camera cuts, stills, a pan and forward motion. Primary depth matched exactly. The table reports the worst group in each column. The criteria are mean RGB8 absolute error ≤0.5, at most 0.1% of pixels with a channel difference over eight levels, and ≤2% increase in temporal edge RMS. These are aggregate checks, and individual pixels can differ.

| Candidate | Max group MAE | Pixels over 8 | Max absolute edge RMS change |
|---|---:|---:|---:|
| [Previous meshlet trial](motion/shuffle+alpha+hitorder+omm-summary.csv) | 0.00073 | 0.00121% | 0.0008% |
| [Short mixed](motion/fast64q-summary.csv) | 0.00546 | 0.01272% | 0.0069% |
| [Split KHR](motion/shuffle+alpha+hitorder+hitsplit+omm-summary.csv) | 0.00085 | 0.00130% | 0.0009% |
| [Compacted](motion/autocompact-summary.csv) | 0.00077 | 0.00109% | 0.0004% |

## Reproduce

Native 3440 × 1440, 427 local lights, ReSTIR DI, Fast ReSTIR GI, local indirect lighting, four RT effects at full rate, jitter and native temporal reconstruction. Each timing run uses 160 warmup frames and 500 measured frames. Each variant runs twice per camera with the order reversed. FPS uses the reciprocal of the mean GPU completion interval. P99 uses the nearest rank across every measured frame, including stalls. These offscreen timings exclude presentation. The target of 99% of frames within 5 ms remains open. Both sweeps used the live desktop. A low-priority CPU build overlapped part of the first sweep. During the [second sweep](compaction/monitor.csv), once-per-second checks found no concurrent Vera viewer.

Launch the default from a [prepared Bistro checkout](../../../docs/bistro.md). Set `VERA_COMPACT_NIGHT_BLAS=0` to disable compaction.

```sh
tools/bistro_view.sh night-di corner --restir-fast
```

The archived raw data uses `auto` for the meshlet control before compaction became the default. The current harness calls that control `autobase`. To remeasure the variants with the [trial tools](../../../docs/experiments.md), first close the viewer.

```sh
split=shuffle+alpha+hitorder+hitsplit+omm
python3 tools/night_trials.py autobase fast64q mixed64q "$split" --out build/layouts --build --pairs 2 --warmup 160 --frames 500
python3 tools/night_trials.py autobase autocompact --out build/compaction --pairs 2 --warmup 160 --frames 500
python3 tools/night_report.py --reference autobase build/layouts build/compaction
python3 tools/night_motion.py --reference autobase --out build/replay --metrics-only fast64q "$split" autocompact
```

[Regression suite](regression.log) · [Default validation](shipped-smoke.log) · [Opt-out validation](disabled-smoke.log) · [Short mixed validation](clasfast-smoke.log) · [Split validation](shuffle+alpha+hitorder+hitsplit+omm-smoke.log)

![Vera rendering the café at night](Vera-Bistro-Cafe-3440x1440.png)

Adapted from [Amazon Lumberyard Bistro, ORCA](https://developer.nvidia.com/orca/amazon-lumberyard-bistro), Amazon Lumberyard, July 2017, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). [Conversion and lighting notes](../../../docs/bistro.md).
