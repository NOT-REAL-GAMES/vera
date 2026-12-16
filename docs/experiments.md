# Full-rate lighting on the RTX 4080

Vera selects five optimizations for renderer-owned Linux devices reporting NVIDIA PCI ID `10de:2704` when point lights, ReSTIR DI and Fast GI are all requested in compute. The profile retains native resolution, four central RT effects, local indirect light, existing sampling weights and temporal histories. See the [paired Bistro measurements and motion comparisons](../results/night/optim/README.md).

- **Shuffle** uses an 8×4 pixel tile laid out by physical lane in one 32-thread compute group. The three XOR exchanges execute with all lanes active. Only devices with a fixed 32-lane subgroup and compute shuffle support use it. The original shared-memory kernel remains available.
- **Alpha** samples cutouts using the resident hardware texture array. It uses manual interpolation within 8/255 of the threshold. The variant requires compact hit eligibility and at least eight bits of subtexel precision. The primary pass still discards uncovered samples.
- **Opacity micromaps** classify repeated material and UV triples into four-state level-five micromaps. Each 32×32 subdivision uses conservative repeated-texture bounds. Unknown regions retain the ordinary candidate shader. Vera builds the micromap before the BLAS, orders both builds explicitly and retains the micromap with its immutable snapshot. Unsupported devices, incompatible geometry and excessive cook sizes retain ordinary traversal. If allocation fails, Vera retries without micromaps.
- **Meshlet hits** group deterministic cutouts into meshlets of up to 64 triangles. The KHR BLAS reads reordered indices for that range only. Compact hit records and opacity references follow the same permutation. After confirming a fully opaque prefix and a cutout suffix, the shuffle kernel can address candidates using the instance’s custom index plus the local primitive index. If the layout or optional allocation fails, Vera retains ordinary addressing. The original raster order and full-precision positions are unchanged. See [the current measurements](../results/night/meshlet/README.md). Set `VERA_TRACE_PROFILE=1` to log the selected optimization during startup.
- **BLAS compaction** replaces the initial structure with a smaller representation after the first build completes. Only the eligible meshlet path selects it automatically. Set `VERA_COMPACT_NIGHT_BLAS=0` to opt out.

The host Vulkan device contract and public ABI are unchanged. Host-provided devices, SER, other GPUs and other workloads skip this night profile. Set `-DVERA_AUTO_4080=OFF` to disable automatic selection of the RTX 4080 profile. The profile adds time and temporary memory during initial cooking. Once the frame timeline covers a build, Vera releases scratch, instance uploads, reordered indices, micromap inputs and temporary cluster buffers. No additional GPU wait is needed. The build and resident memory measurements appear separately in the [report](../results/night/meshlet/README.md).

## Sparse visibility on AMD integrated GPUs

Default builds combine [near-first visibility, alpha tiles and meshlet-ordered ray hits](rendering-pipeline.md) for eligible sparse RT scenes on AMD integrated GPUs. The [Bistro comparison](../results/amd-bistro/README.md#alpha-tiles-and-meshlet-hits) uses a Ryzen 9 7900X iGPU. Explicit experiment lists and `-DVERA_EXPERIMENTS=control` bypass automatic selection.

Use `VERA_TRACE_PROFILE=1` to check activation. The following environment settings isolate each change without rebuilding or changing the ray grid.

| Setting | Effect |
| --- | --- |
| `VERA_SPARSE_ALPHA_TILES=0` | Use RGBA alpha gathers for every primary cutout. Keep near-first ordering. |
| `VERA_SPARSE_MESHLETS=0` | Keep the ordinary ray hit order and candidate shader. Also disables sparse BLAS compaction. |
| `VERA_COMPACT_SPARSE_BLAS=0` | Keep meshlet hit ordering but skip the temporary second BLAS and TLAS. |

## Isolate a change

Pass `-DVERA_EXPERIMENTS=control` for the portable reference or provide a comma-separated list to override the automatic profile. Use separate build directories. In the trial tools, names separated by `+` denote a combination.

| Option | Change |
| --- | --- |
| `alias` | Pack both 16-bit lamp IDs and inverse PDFs into one 16-byte Walker lookup. |
| `blocked` | Skip scoring blocked DI history after eligibility checks while preserving its proposal count. |
| `lean` | Delay distance and RGB evaluation until a direct-light winner is chosen. |
| `shuffle` | Use the subgroup DI filter described above. |
| `early` | Validate a Fast GI proposal before computing the second response. Preserve fresh history on rejection. |
| `zero` | Elide exactly zero-throughput rays and backfacing secondary shadow map lookups. Protect GI writers. |
| `materials` | Use two float4 records per secondary material for base, metalness and emission. |
| `metadata` | Load the stored geometric normal only for a fresh GI winner that writes history. |
| `omm` | Use four-state opacity micromaps when compatible. |
| `alpha` | Filter primary alpha using the hardware texture array with threshold fallback. |
| `prefix` or `dict` | Compare a contiguous 16-byte coverage stream with a deduplicated stream using packed 16-bit indices. Mutually exclusive. |
| `remap` | Reorder uploaded vertices by first use and update the matching indices. |
| `vertex` | Use a 20-byte visibility stream when the UVs round-trip through half precision. |
| `clas` | Build NV triangle clusters and a cluster BLAS with meshoptimizer, using the original source records for shading. |
| `claslocal` | Store hit records in cluster order. Requires `clas`. The rough and moon experiments index this buffer using raster IDs and are incompatible. |
| `hitorder` | Keep a KHR triangle BLAS and group the cutout indices and secondary hit records into 64-triangle meshlets. The inline shader reads the hit record directly. |
| `clasmix` | Keep a KHR BLAS for opaque geometry and use a second instance with clusters for deterministic cutouts. Requires `clas` and `claslocal`. |
| `clasfast` | Use a biased cluster base for candidate and committed hits. Requires `clasmix`. |
| `hitsplit` | Put the opaque and cutout ranges into separate conventional KHR BLASes and store each range’s base in the instance custom index. Requires `hitorder`. |
| `hitcompact` | Measure the compacted size of the conventional BLAS and replace it after the original build completes. Requires `hitorder` with a single BLAS. |
| `hiz` | Draw near clusters, reduce current-frame maximum depth at 8×8 and 32×32, then reject only provably hidden distant clusters. |
| `barriers` | Specialize internal attachment barriers. Preserve external handoffs and reservoir dependencies. |
| `rough` | Reconstruct one weak, rough reflection per eligible quad from three neighboring radiances. |
| `bounce` | Compare both secondary shadow outcomes through GI selection and revalidation. Skip the query only if the path and validation choices agree and both display differences are at most 1/255. |
| `moon` | Replace one directional query when three current neighbors and the directional map agree. |

The last three experiments are **adaptive**. They run inside the fused night kernel. The outer API rates stay at one, so count actual queries separately. Rough reflection and directional reconstruction require matching history and a compatible non-cutout quad. Neither reconstructs the rotating GI writer. None of the adaptive experiments is automatically selected.

## Reproduce the measurements

Start in the project root with Slang on PATH, the [Bistro exterior](bistro.md) in `build/bistro`, the saved night rig and the usual build dependencies. The scripts below use Linux, Ninja and Python 3.11+. Motion comparison additionally uses NumPy, Pillow, g++ with OpenMP, FFmpeg and about 22 GiB of temporary space. Pass `--scratch` to change its location.

```sh
python3 tools/night_trials.py control shuffle+omm+alpha --out build/trials --build --pairs 3
python3 tools/night_report.py build/trials
python3 tools/night_motion.py --reference control --out build/motion shuffle+omm+alpha
python3 tools/night_trials.py counters omm+counters rough+moon+bounce+counters --build-only --out build/trials
python3 tools/night_counts.py counters omm+counters rough+moon+bounce+counters --out build/counts.csv
cmake --build build --target vera-night-stats
build/vera-night-stats 0 build/optim/{control/generated/csNightFast1,shuffle+omm+alpha/generated/csNightShuffle}.spv
```

The trial script records the device, camera, build hashes and raw timings. Each pair runs both variants, reversing the order in successive pairs. It checks full residency, requested rates and the Fast GI compute path. `night_report.py` pools every raw completion interval and computes the nearest-rank P99 and fraction at or below 5 ms. The normal 120 FPS miss counter uses a different threshold. The `timestamps` experiment records only frame start and end.

Use `counters` only for untimed diagnostic builds. Atomics and per-slot mapped readback distort performance. The driver statistics utility compiles a separate pipeline using `VK_KHR_pipeline_executable_properties`. Its values describe compiled code. Achieved occupancy requires a hardware profiler.

## Hardware cluster experiments

The [Bistro measurements](../results/night/cluster/README.md) cover the original full-scene layout, direct hit records and a mixed TLAS. The [separate build study](../results/night/cluster/build.md) measures GPU build stages and CPU preparation.

Build these experiments in a dedicated directory. They require a renderer-owned Vulkan device, a compatible resident scene and the full-rate night compute path. The CLAS variants also require `VK_NV_cluster_acceleration_structure`. Mixed mode requires an opaque prefix followed by an alpha-tested suffix in the uploaded index buffer. It rejects blended or transmissive surfaces. All cluster modes require an explicit trial. The default renderer bundles the [meshoptimizer subset](../third_party/meshoptimizer/README.md) needed for spatial ordering. Set `VERA_MESHOPT_SOURCE` to a full checkout for the standalone study tools.

`VERA_CLUSTER_CAP` accepts 32, 64, 128 or 256. The first two also set the maximum vertex count to 32 or 64. The larger layouts use 256 vertices. `VERA_CLUSTER_GRID=1` enables the protected 0.061 mm grid for the ray geometry. The default for a dedicated cluster binary is a 256-triangle cap and full precision.

Use `hitbase` to isolate the candidate address shortcut and `hitlayout` to isolate the spatial reordering. The combined `hitorder` build uses full-precision geometry and the same two KHR geometry ranges as the regular renderer. It needs the same opaque prefix and masked suffix. The cutout range gets a separate reordered index buffer, while the camera retains its original geometry. The primitive ID addresses a compact hit record in the same order. Only the non-opaque range can invoke the inline alpha test. The `hitorder` build requires no NV cluster extension.

The normal Linux RTX 4080 meshlet profile uses the same single-BLAS compaction as the dedicated `hitcompact` build. Vera records the [size query](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdWriteAccelerationStructuresPropertiesKHR.html) alongside the original build, then reads its result after normal timeline completion. A later frame records the [compact copy](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdCopyAccelerationStructureKHR.html) and a replacement TLAS. The old pair stays live until that frame completes. A skipped or failed replacement allocation leaves the original available. The option reduces steady-state memory. Startup still needs room for the initial build.

Use the `auto` trial to verify the measured profile on the target GPU. The harness checks the meshlet, shader and micromap log markers. Use `autobase` to disable compaction and `autocompact` to require it in the same binary. `fast64q` selects the shorter mixed handler. Its masked cluster IDs store the record base minus one. Adding one makes [the non-cluster ID](https://github.khronos.org/SPIRV-Registry/extensions/NV/SPV_NV_cluster_acceleration_structure.html) wrap to zero on opaque hits. Both paths then add the local triangle index. This removes the committed instance lookup while preserving the alpha test.

The trial aliases are `clas` for source-mapped records, `local` for directly indexed records, `micro` for directly indexed records with opacity micromaps, and `mixed` for clustered cutouts with micromaps and conventional opaque geometry. Append a cap and `f` for float or `q` for quantized positions. For example, `mixed64q` uses 64-triangle clusters for cutouts only. The aliases keep subgroup filtering and hardware alpha sampling enabled. The diagnostic `VERA_CLUSTER_AUDIT` option replaces the compute lighting output with source IDs. Keep diagnostic builds separate from timing builds.
