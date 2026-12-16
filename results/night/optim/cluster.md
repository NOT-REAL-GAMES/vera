# Bistro spatial clusters and position precision

The [CPU measurements](cluster.csv) favor a **0.061 mm shared grid and up to 256 triangles and 256 vertices per cluster**. This option retains a maximum displacement of 0.05286 mm while using only 0.65% more space than the smallest tested representation. It preserves shared positions, winding and the degeneracy of every triangle. The device study below measures acceleration structure storage. The [renderer benchmark](../cluster/README.md) checks ray hits, frame intervals and image quality with the same layout.

| Triangle cap | Grid spacing | Clusters | Packed input | Maximum displacement | Faces collapsed / flipped before protection |
|---:|---:|---:|---:|---:|---:|
| 128 | 0.122 mm | 26,441 | 38.66 MiB | 0.106 mm | 129 / 201 |
| 128 | 0.061 mm | 26,441 | 38.41 MiB | 0.053 mm | 55 / 154 |
| 256 | 0.122 mm | 16,119 | 37.80 MiB | 0.106 mm | 129 / 201 |
| 256 | 0.061 mm | 16,119 | 38.05 MiB | 0.053 mm | 55 / 154 |

The baseline of 56.17 MiB counts welded float3 positions and uint32 triangle indices. The packed estimate counts 32 header bytes per cluster, three byte indices plus one uint32 source ID per triangle, 6 bytes per quantized vertex, 12 bytes per full-precision vertex and the shared exception table. These are **serialized geometry inputs**. GPU scratch, decoded inputs, driver BVH storage, alignment padding and surface attributes are outside both figures. Vera currently shares geometry between rendering and acceleration structure builds, so a second compressed copy can increase live memory.

## Device memory

The [Vulkan measurements](cluster-device.csv) cover all 2,832,120 triangles on a GeForce RTX 4080 running driver 620.73.04. The GPU decoded each packed vertex to the expected position. The builds used the same opaque and cutout split, full float3 position input to the driver and zero hardware position truncation. Both conventional and clustered builds excluded opacity micromaps.

| GPU configuration | Structure allocations | Source ID table | Combined |
|---|---:|---:|---:|
| Conventional KHR BLAS after compaction | 82.64 MiB | — | 82.64 MiB |
| 128 triangles, original float positions | 53.18 MiB | 10.80 MiB | 63.98 MiB |
| 128 triangles, shared 0.061 mm grid | 47.34 MiB | 10.80 MiB | 58.14 MiB |
| 256 triangles, original float positions | 48.89 MiB | 10.80 MiB | 59.70 MiB |
| 256 triangles, shared 0.061 mm grid | 43.45 MiB | 10.80 MiB | **54.25 MiB** |

The best combination reduced this part of residency by **34.35%** relative to the compacted conventional BLAS. Using the grid saved a further 5.44 MiB relative to the same 256-triangle clustering with original float positions. The ordinary uncompacted reservation was 188.92 MiB. These figures exclude build inputs, scratch, temporary address arrays, surface attributes and top-level acceleration structures.

The device tool uses `vkCmdCopyAccelerationStructureKHR` to compact the conventional reference. It first builds [NV clusters with implicit destinations](https://docs.vulkan.org/refpages/latest/refpages/source/VkClusterAccelerationStructureCommandsInfoNV.html) to obtain actual addresses and sizes, verifies that object ranges are valid and disjoint, then rebuilds with explicit aligned destinations. Each cluster ID holds the first entry of its source triangle map. The table counts the explicit destination allocations for all clusters and their parent BLAS. The larger implicit reservations and temporary buffers remain visible in the CSV for capacity planning.

## Reproduce

Use a local meshoptimizer checkout exposing `meshopt_buildMeshletsSpatial`. This run used meshoptimizer 1.1.

```sh
cmake -S . -B build/cluster -DCMAKE_BUILD_TYPE=Release -DVERA_MESHOPT_SOURCE=/path/to/meshoptimizer
cmake --build build/cluster --target vera-cluster-study
build/cluster/vera-cluster-study build/bistro/exterior.vera > cluster.csv
# Optional device run requires VK_NV_cluster_acceleration_structure with 256 vertices and 256 triangles.
cmake --build build/cluster --target vera-cluster-device
build/cluster/vera-cluster-device build/bistro/exterior.vera > cluster-device.csv
```

## Checks

- Preserve the original triangle ID and ordered position triple of every face, including duplicate faces. Weld equal positions across UV seams and split opaque and cutout triangles for spatial clustering. Use 256 vertices, minimum one quarter of the triangle cap and fill weight 0.5.
- Normalizing positions separately to each cluster's 16-bit bounding box made 562,635 of 583,602 repeated positions disagree with their first copy at the 256 cap. The largest difference was 0.461 mm. Visible crack risk still requires image tests.
- Snap positions to a shared power-of-two grid, then store a local integer origin and 16-bit deltas. Preserve full precision for oversized clusters and faces with altitude below four grid steps, a normal deviation over one degree or changed degeneracy. Propagate exact coordinates across cluster boundaries and recheck neighboring faces until stable. Verify every decoded copy against its shared coordinate.
- At the recommended spacing, 15 cutout triangles exceeded the normal limit before protection. All protected cases passed. The source contains 18 degenerate opaque triangles. No tested protected case introduced or removed a degenerate face. Counts for shared storage are charged once, in opaque then cutout order.

Both tools run independently of the renderer. The device test builds acceleration structures without tracing rays. See the [integrated CLAS measurements](../cluster/README.md) for rendered FPS, image comparisons and the larger allocations retained by the renderer.
