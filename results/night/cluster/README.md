# Meshoptimizer in Vera’s Bistro renderer

**Vera ran fastest in the paired test with hardware KHR triangles and a simpler inline hit handler.** On the RTX 4080, the combined meshlet-order and candidate-address change raised throughput from 156.0 to 168.4 FPS (+7.9%) across four native 3440 × 1440 night views. It won all eight paired runs. Restricting NV clusters to cutouts saved 31.7% of tracked ray allocations but averaged 151.9 FPS (−2.6%). This was the original opt-in comparison. The [new default and memory study](../meshlet/README.md) updates the KHR path and releases build inputs after GPU completion. Clustered BLAS remains opt-in.

The combined path reached 196.8 FPS in the canopy view, including one run at 205.3. Across the two runs, 53.8% of those frames met 5 ms. The other three views had no frames within 5 ms in the confirmation sweep. The 99% target remains open.

## Same renderer, three ways to reach a hit record

The 4080 profile builds a conventional KHR triangle BLAS with an opaque range and a cutout range. The cutouts carry four-state opacity micromaps (OMM). The two experimental paths keep all primary raster indices, full-rate ray settings, opacity micromaps and ReSTIR histories unchanged.

* **Clustered cutouts.** A single TLAS references two instances. A conventional BLAS contains 2,544,926 opaque triangles. A second BLAS holds 11,770 NVIDIA cluster acceleration structures (CLAS) built from the 287,194 masked triangles. The confirmed layout limits each cluster to 64 vertices and 64 triangles. It snaps eligible positions to a shared 0.061 mm grid and pins vertices shared with the conventional BLAS. Slang uses the cluster's base plus the local primitive index to read the secondary record. Regular timing builds need no per-hit source table.
* **KHR with meshlet-ordered hits.** The hardware still receives one conventional triangle BLAS. Its masked index range, secondary hit records and micromap references share the same spatial meshlet order. Only cutouts can generate candidates. The inline handler reads the compact UV and material record directly using the candidate primitive and the instance's base. Full-precision ray positions are retained. The extra index buffer occupies 3.29 MiB.

[Vulkan’s ray traversal rules](https://docs.vulkan.org/spec/latest/chapters/raytraversal.html) distinguish triangle tests, candidates and procedural bounding boxes. A closest-hit shader runs after selection. An any-hit shader can decide whether to accept a candidate. [Cluster IDs](https://github.khronos.org/SPIRV-Registry/extensions/NV/SPV_NV_cluster_acceleration_structure.html) are available in these shaders and in inline ray queries. The experiments use the existing inline compute path. Replacing triangles with procedural bounding boxes would require shader code to perform the tests inside each box. No procedural ray intersection or separate hit-shader pipeline was benchmarked.

## Confirmation run

| Layout | FPS | P99 ms | Frames ≤5 ms | Lighting ms | Ray allocations MiB |
|---|---:|---:|---:|---:|---:|
| KHR + OMM | 156.0 | 8.95 | 0.575% | 5.52 | 416.81 |
| Mixed + OMM · 64 grid | 151.9 | 9.03 | 0.00% | 5.70 | 284.72 |
| KHR meshlet hits + OMM | 168.4 | 8.06 | 13.45% | 5.04 | 420.10 |

[Per-camera and per-run timings](order/summary.csv) · [Pooled camera data](order/pooled.csv) · [Pooled frame totals](order/overview.csv)

The standard profile averaged 6.409 ms per frame. The combined path averaged 5.940 ms. Fused lighting decreased by 0.482 ms. The 5 ms budget still needs about 0.94 ms off the mean, with a larger improvement needed for the 8.06 ms P99.

| Camera | KHR FPS | Mixed FPS | KHR meshlet hits FPS | KHR meshlet hits P99 |
|---|---:|---:|---:|---:|
| Café | 139.5 | 133.2 | 151.0 | 8.35 ms |
| Bookshop | 165.5 | 159.0 | 171.8 | 7.62 ms |
| Canopy | 178.9 | 178.7 | 196.8 | 6.67 ms |
| Moving camera | 146.2 | 144.1 | 160.4 | 8.06 ms |

## What caused the gain?

The combined path changes both input order and shader code. To separate these, a second sweep used conventional hardware triangles throughout. In the ordinary handler the candidate ID is derived from its geometry index, instance stride and local triangle number. In this scene, only geometry 1 can yield a non-opaque candidate. The shorter expression adds the instance stride to the local triangle number. A build-time classification check rejects incompatible layouts. Closest-hit decoding still handles both geometry ranges.

| Layout | FPS | P99 ms | Frames ≤5 ms | Lighting ms | Ray allocations MiB |
|---|---:|---:|---:|---:|---:|
| KHR + OMM | 146.7 | 9.81 | 0.60% | 5.90 | 416.81 |
| KHR shortcut only + OMM | 164.4 | 8.46 | 13.80% | 5.15 | 416.81 |
| KHR layout only + OMM | 145.0 | 10.22 | 0.20% | 5.96 | 420.10 |
| KHR meshlet hits + OMM | 162.9 | 8.40 | 19.00% | 5.22 | 420.10 |

The candidate shortcut alone won in all four views and increased pooled throughput by 12.1% in this single sweep. Spatial reordering alone reduced pooled throughput by 1.2%. It helped the canopy but lost in the other three views. With both changes enabled, throughput rose by 11.0% against the same control. The best single canopy run in this sweep reached 209.9 FPS with only 76% of frames within 5 ms.

This points to the simpler shader as the first optimization to keep for this specific two-range layout. The spatial order by itself did not produce a general speedup. The standalone shortcut also passed all 293 matched frames with identical primary depth. It needs no meshoptimizer dependency, extra index buffer or NV cluster extension. Neither the isolated sweep nor the paired run identifies a specific GPU instruction stall. Driver compilation and desktop clock variation may also affect the results. The shortcut is enabled with `-DVERA_EXPERIMENTS=shuffle,alpha,hitbase,omm` in a dedicated build. [Shortcut motion results](controls/motion/shuffle+alpha+hitbase+omm-summary.csv)

The [shader hashes](controls/shaders.sha256) match exactly between KHR and layout alone, and between the shortcut alone and the combined path. Each control used one 500-frame run per camera. The first control café run overlapped CPU-only preview generation. Treat small differences in this exploratory sweep cautiously. [Measurements by camera](controls/pooled.csv) · [Control totals](controls/overview.csv)

## Screening results

Each table uses its own reference. FPS is 1,000 divided by the mean GPU completion interval in milliseconds across equal numbers of frames per view. P99 is the nearest-rank value across every interval in that row. Lighting is the mean GPU time for the combined shading pass. Ray allocations include the top-level structure, build scratch, geometry specific to the trial, staging and retained helper buffers. This metric counts allocations in the ray subsystem, including host-visible memory. It does not measure total VRAM consumption.

### Full-scene clusters with an explicit source map

| Layout | FPS | P99 ms | Frames ≤5 ms | Lighting ms | Ray allocations MiB |
|---|---:|---:|---:|---:|---:|
| KHR without OMM | 150.1 | 9.43 | 0.00% | 5.80 | 343.72 |
| Mapped CLAS · 128 float | 118.9 | 12.18 | 0.00% | 7.53 | 216.38 |
| Mapped CLAS · 128 grid | 121.3 | 11.37 | 0.00% | 7.37 | 216.38 |
| Mapped CLAS · 256 float | 85.0 | 17.60 | 0.00% | 10.89 | 241.01 |
| Mapped CLAS · 256 grid | 88.8 | 17.76 | 0.00% | 10.40 | 241.01 |
| KHR + OMM | 155.0 | 9.40 | 0.20% | 5.57 | 416.81 |

The 128-triangle grid saved 127.34 MiB of tracked ray allocations versus conventional KHR without micromaps. It cost 1.57 ms more in the fused lighting pass. Raster visibility averaged 0.66 ms in both. The faster conventional profile spent 5.57 ms in lighting alone on this run, already above a 5 ms frame target. Changing how the rasterizer submits visible meshlets alone cannot close that gap.

[Two paired runs per camera](paired/pooled.csv) · [Full-scene totals](overview.csv)

### Smaller clusters and directly indexed hit records

| Layout | FPS | P99 ms | Frames ≤5 ms | Lighting ms | Ray allocations MiB |
|---|---:|---:|---:|---:|---:|
| KHR + OMM | 153.9 | 9.03 | 0.30% | 5.61 | 416.81 |
| Direct CLAS · 128 grid | 123.8 | 11.15 | 0.00% | 7.21 | 194.77 |
| Direct CLAS · 32 grid | 111.3 | 12.97 | 0.00% | 8.10 | 327.49 |
| Direct CLAS · 64 grid | 122.3 | 11.46 | 0.00% | 7.31 | 267.13 |
| Direct CLAS + OMM · 32 grid | 127.5 | 10.69 | 0.00% | 6.97 | 454.56 |
| Direct CLAS + OMM · 64 grid | 136.4 | 10.03 | 0.00% | 6.45 | 383.57 |

The smaller trials pair vertex limits with triangle caps. The original 128- and 256-triangle trials use 256 vertices per cluster. [NVIDIA’s animated clusters sample](https://github.com/nvpro-samples/vk_animated_clusters/blob/main/README.md) also discusses 64/64 as a starting point and the build versus trace tradeoff. The direct path avoids an 11,328,480-byte GPU source-ID table, its staging copy and a dependent load. The 64-triangle configuration benefits from [cluster opacity micromaps](https://docs.vulkan.org/refpages/latest/refpages/source/VkClusterAccelerationStructureBuildTriangleClusterInfoNV.html) on the 4080. The direct and micromapped variants have identical compute shader binaries. Their acceleration structure inputs differ.

[One run per camera](small/pooled.csv) · [Smaller cluster totals](small/overview.csv)

### Opaque KHR plus clustered cutouts

| Layout | FPS | P99 ms | Frames ≤5 ms | Lighting ms | Ray allocations MiB |
|---|---:|---:|---:|---:|---:|
| KHR + OMM | 150.6 | 9.68 | 0.25% | 5.73 | 416.81 |
| Mixed + OMM · 128 grid | 151.0 | 8.68 | 0.00% | 5.73 | 261.43 |
| Mixed + OMM · 32 grid | 147.0 | 9.16 | 0.00% | 5.93 | 294.45 |
| Mixed + OMM · 64 float | 148.2 | 9.89 | 0.00% | 5.84 | 284.72 |
| Mixed + OMM · 64 grid | 151.3 | 8.83 | 0.00% | 5.73 | 284.72 |

The 64-triangle grid led this screening round by less than half a percent. We selected it for a fresh alternating-order comparison. The 128-triangle variant had the smallest allocation in this group. All mixed variants target opaque and alpha-tested geometry only. The result does not cover transmission or blended materials.

[One run per camera](mixed/pooled.csv) · [Mixed totals](mixed/overview.csv)

## Build cost and stored size

The [standalone build timings](build.md) measure stages independently. With two passes to discover and use the exact storage sizes, the summed stage medians were 3.84 ms for 128 grid and 5.37 ms for 256 grid versus 7.22 ms for a compacted KHR BLAS. Right-sized allocations were 58.14 MiB and 54.25 MiB including the explicit map, versus 82.64 MiB for compacted KHR. CPU preparation and verification took about 1.6 seconds for the full scene. These timings exclude input loading and the TLAS.

The integrated trials use CPU-decoded positions, a single implicit cluster build and an explicit parent build. This lets the GPU build the TLAS in the same command buffer without sizing readbacks. The extra allocations are included in the tables above. Precompute the spatial layout for static assets before considering this for streaming. These trials use resident snapshots and do not measure streaming or on-demand rebuilds.

## Ray and image checks

[Source stream checks](streams.csv) verified the original four layouts preserved all 2,832,120 triangles and their corner order. The largest protected displacement was 0.052858 mm.

The [one-ray diagnostic](ray-summary.csv) reconstructs primary surfaces and traces one secondary ray per covered pixel. Reflection and GI directions alternate across a checkerboard. The pass includes material evaluation, ray setup, traversal, candidate opacity tests and ID output. It does not isolate RT-core cycles. At the café its median time was 1.76 ms for conventional KHR without micromaps, 2.59 ms for 128 grid and 2.70 ms for 256 grid. These are separate instrumented runs.

The [source ID comparison](audit.csv) covers 13,902,789 rays per variant across three cameras. With 256 grid, 125 hits became misses, 110 misses became hits and 62,221 rays hit another triangle. Even full-precision 256 clusters changed 44,378 ray outcomes, including 36 switches between hit and miss. A different source ID alone does not establish a visible surface change. The [64-triangle mixed audit](mixed/audit.csv) found 208 switches between hit and miss and 51,671 different hit IDs against the non-micromapped KHR reference. Primary coverage was unchanged. Alpha micromaps, order, traversal and precision can all affect this comparison.

Each [motion test](../../../tools/night_motion.cpp) compares 293 native color and D32 frames, including five history resets, three fixed views, a café pan and street travel. The mixed and meshlet-ordered paths both preserved primary depth exactly. The largest sequence mean absolute channel errors were 0.00543 and 0.00082 levels out of 255 respectively. On the moving camera, 0.00983% of pixels for mixed and 0.00086% for meshlet order differed by more than eight levels in any RGB channel. Rare individual pixels differed by up to 168 and 154 levels across the tests. Both passed the existing temporal and image checks. The two independent KHR reference runs themselves differ slightly, so the small errors include run-to-run noise.

The preview frames come from the last measured image of each quality sequence. Amplified differences are computed at native resolution before scaling and compression. Each comparison uses its own reference capture. [Native KHR](order/motion/corner-base.png) · [Meshlet-ordered KHR](order/motion/corner-shuffle+alpha+hitorder+omm.png) · [16× absolute difference](order/motion/corner-shuffle+alpha+hitorder+omm-diff16.png)

[Early 128-grid comparison](motion/clas128q-summary.csv) · [Early 256-grid comparison](motion/clas256q-summary.csv) · [Mixed camera summary](mixed/motion/mixed64q-summary.csv) · [Meshlet-ordered KHR camera summary](order/motion/shuffle+alpha+hitorder+omm-summary.csv)

## Measurement conditions

RTX 4080, Linux driver 620.73.04, Release C++23 and Slang. Native 3440 × 1440, jittered temporal filtering, 427 local lights, compute with ReSTIR DI and Fast ReSTIR GI, all four effects at rate one. Each run used 160 warmup frames followed by 500 timed frames at the café, bookshop, canopy or moving camera. No dynamic resolution, adaptive ray reduction or SER. Each row includes all four views. Repeated rounds reverse both variant and view order. Benchmarks are offscreen and include idle gaps between GPU completions. Display, input and PCIe latency are outside this measurement.

The harness checks residency, revision, ray rates, frame counts, benchmark configuration and successful uploads. The short Vulkan validation runs and separate readback comparisons are excluded from FPS. Small differences between rounds on this desktop GPU warrant caution. Low-priority CPU compilation overlapped portions of the screens and the second confirmation pass. GPU rendering tests ran one variant at a time. Diagnostic replays and validation were excluded from timed runs.

[Reproduction commands](reproduce.md) · [Default and cluster regression tests](regression.log) · [Mixed validation](clasmix-smoke.log) · [Meshlet-order validation](shuffle+alpha+hitorder+omm-smoke.log)
