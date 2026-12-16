# Bistro acceleration structure build benchmark

The 128-triangle meshoptimizer layout with protected quantization had the lowest GPU build cost. Its estimated **3.84 ms** includes both the initial size discovery build and the rebuild into smaller allocations. The 256-triangle layout used **3.89 MiB less** and took an estimated **5.37 ms**. The compacted KHR reference took **7.22 ms**.

The CPU spent about **1.6 seconds** preparing and checking the entire quantized Bistro exterior. Cook the spatial partition and packed data once for static geometry. These measurements concern building the acceleration structures. The [rendering tests](README.md) measure the ray workload and frame rates separately.

## GPU build stages

Release build with `VERA_EXPERIMENTS=control`, RTX 4080, Linux driver 620.73.04, Ryzen 9 7900X, meshoptimizer 1.1. The 2,832,120 input triangles include opaque and alpha-tested geometry. Both builds exclude opacity micromaps and the top-level acceleration structure. The [packing study](../optim/cluster.md) describes the shared 0.061 mm grid and full-precision exceptions.

| Layout | Decode | First CLAS | First parent | Rebuild CLAS | Rebuild parent | Estimated total | Resident |
|---|---:|---:|---:|---:|---:|---:|---:|
| 128 float | — | 1.819 | 0.179 | 1.817 | 0.179 | 3.99 ms | 63.98 MiB |
| 128 grid | 0.031 | 1.727 | 0.179 | 1.725 | 0.179 | **3.84 ms** | 58.14 MiB |
| 256 float | — | 2.607 | 0.172 | 2.604 | 0.171 | 5.56 ms | 59.70 MiB |
| 256 grid | 0.023 | 2.503 | 0.171 | 2.502 | 0.171 | 5.37 ms | **54.25 MiB** |

Stage columns show pooled median GPU milliseconds. The conventional KHR build measured 7.056 ms without compaction. Enabling compaction yielded a median of 7.023 ms for the build and size query, then 0.284 ms for the GPU copy. The compacted BLAS uses 82.64 MiB.

The clustered tool first builds triangle cluster acceleration structures (CLAS) using implicit destinations. It reads back object sizes, then builds them again at explicit offsets in a smaller allocation. The parent BLAS goes through the same process referencing the explicit clusters. If sizes are already known, decode plus just the explicit builds total an estimated 1.93 ms for 128 grid or 2.70 ms for 256 grid. Those figures exclude all size discovery. The conventional KHR and clustered tools here use the same fast-trace build preference.

The integrated rendering trial builds the leaves once with implicit destinations and the parent once with an explicit destination. It prepares decoded positions on the CPU. Adding just those two GPU stage medians per run gives estimates of **1.91 ms** for 128 grid and **2.67 ms** for 256 grid, or 2.00 ms and 2.78 ms for the float layouts. This estimate omits source-map upload and TLAS construction. The integrated trial reserves more space to avoid the sizing readback and rebuild.

The standalone resident figures count the explicit cluster allocations, parent BLAS and source triangle map. Scratch, temporary buffers, shading inputs and the original geometry remain outside this comparison. The [memory run](build-memory.csv) records those build reservations and scratch sizes separately.

## CPU preparation

| Layout | Spatial clustering | Allocation and ID remap | Quantization and protection | Pack and verify | Total including shared preprocessing |
|---|---:|---:|---:|---:|---:|
| 128 float | 969 ms | 207 ms | — | — | 1.332 s |
| 128 grid | 969 ms | 207 ms | 204 ms | 66 ms | 1.604 s |
| 256 float | 977 ms | 235 ms | — | — | 1.355 s |
| 256 grid | 977 ms | 235 ms | 198 ms | 70 ms | 1.620 s |

Shared preprocessing took a median of 165 ms for position welding and class partitioning. Timings start after reading the resident scene and exclude Vulkan object setup, staging and uploads. Spatial clustering measures the two `meshopt_buildMeshletsSpatial` calls. Remapping includes memory allocation, triangle matching and checks on original IDs. Each grid run also checks every decoded vertex on the GPU against its CPU counterpart outside the timed build stages.

## Method

Six independent processes alternated forward and reverse cap and precision order. Each component received at least four warmups and 160 ms of warmup time, then 21 isolated GPU timestamp samples. That gives 126 samples per clustered stage. The two precision variants share one KHR reference per cap, yielding 252 KHR samples. Each process prepared CPU geometry once per cap.

Composite GPU figures use the median across runs of each run's summed stage medians. Components were timed independently, so totals are estimates and can differ from the sum of the pooled medians in the tables. They exclude submission gaps, allocation, synchronization with the host, address planning, validation readback and rendering. Repeated warm-buffer costs may be lower than first-use costs.

The [initial pilot](build-pilot) kept a CPU walk over mapped device memory between unpack and build. It produced an idle gap and unstable timings for the following operation. The reported runs use a cached transfer for verification after both builds and a timed warmup before each stage. All reported samples are retained. A [separate validation run](build-validation.log) completed with the Khronos layer enabled.

[Full stage statistics](build-summary.csv) include raw minima, maxima and p95 for each GPU stage. [Hashes](build-hashes.txt) identify the tested executable and scene.

## Reproduce

Run from the repository root with a writable output folder. The standalone tool needs an NV cluster-capable GPU with 256 vertices and triangles per cluster.

```bash
cmake -S . -B build/cluster -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DVERA_EXPERIMENTS=control -DVERA_MESHOPT_SOURCE=/path/to/meshoptimizer \
  -DVERA_VIEWER=OFF -DBUILD_TESTING=OFF
cmake --build build/cluster --target vera-cluster-device
mkdir -p build/cluster/timings
cp results/night/cluster/build-summary.py build/cluster/timings/
for n in 1 2 3 4 5 6; do
    order=()
    if (( n % 2 == 0 )); then order=(--reverse); fi
    build/cluster/vera-cluster-device build/bistro/exterior.vera --timings 21 "${order[@]}" \
      > "build/cluster/timings/build$n.csv" || exit 1
done
python3 build/cluster/timings/build-summary.py
```
