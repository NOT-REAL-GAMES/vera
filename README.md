# Vera

Vera is an experimental C++23 rendering library for Vulkan 1.4. It ships a C ABI, a C++ wrapper, a Slang shader build, an SDL3 viewer, an offline asset converter and two headless benchmark tools. [Measured results](results/README.md) cover the RTX 4080. The full release criteria remain open.

[Amazon Lumberyard Bistro](docs/bistro.md) includes a playable exterior, reproducible FBX and DDS conversion, and [native RTX 4080 comparisons](results/radiance/README.md). The [full-rate compute path](docs/rendering-pipeline.md) shares a ray between AO and diffuse GI. With the pack ready, run `tools/bistro_view.sh rt corner` and use **R** to toggle the ray effects. Append `--restir-fast` for [optimized Fast ReSTIR GI](results/visibility/README.md) or `--restir-gi` for [full-resolution reservoirs](results/restir/README.md).

To open the [Bistro café at night](docs/bistro.md#night-lighting), run `./vera-viewer --scene bistro/exterior.vera --rt --night` from `build/` with the pack and `bistro/night.lights` ready. This enables ReSTIR DI and Fast ReSTIR GI with [427 shadow-casting lights and one diffuse bounce](results/night/bounce/README.md). Press **F7** to toggle direct-light reuse. The [light list and API](docs/lighting.md#clustered-night-lighting) also work with other compatible resident scenes.

Night mode defaults to jittered KRU Native AA at 3440 × 1440 with [ray denoising](docs/reconstruction.md#ray-denoising). Append `--no-denoise` to keep KRU alone. See the [Native AA and Quality motion tests and Performance noise measurements](results/night/kru-rays/README.md). Append `--preset quality`, `--preset balanced` or `--preset performance` to upscale from 2580 × 1080, 1720 × 720 or 1147 × 480. Use `--preset off` for unfiltered native rendering. See the [four-preset comparison](results/night/kru/README.md), the [Balanced and Performance motion update](results/night/kru-motion/README.md) and the [hedge normal correction](results/night/hedge/README.md). Older Bistro packs need reconversion to include the hedge fix.

The viewer defaults to mailbox presentation when available and falls back to FIFO. Use `--vsync` for FIFO or `--no-vsync` to request immediate presentation, which can tear. The title shows the [active mode and submission rate](docs/viewer.md#presentation-and-v-sync).

On Linux RTX 4080 systems, Vera’s full-rate night compute profile uses [meshlet-ordered cutout hits and a shorter inline alpha test](results/night/meshlet/README.md) with conventional KHR triangles. Vera compacts this BLAS automatically after the initial build. Set `VERA_COMPACT_NIGHT_BLAS=0` to opt out. It also uses [subgroup filtering, hardware alpha sampling and four-state opacity micromaps](docs/experiments.md) when supported. NVIDIA [clustered BLAS](results/night/cluster/README.md) remains opt-in. [Download the native 3440 × 1440 café render](results/night/meshlet/Vera-Bistro-Cafe-3440x1440.png).

The [RTX 4080 shader execution reordering experiment](results/night/ser/README.md) includes native night captures, paired frame timings and a direct check of how the GPU regrouped invocations. The original compute pipeline remains the default.

For a [daylight Bistro run on the Ryzen 9 7900X iGPU](results/amd-bistro/README.md), use `./vera-viewer --scene bistro/exterior.vera --gpu 1` from `build/`. Adjust the adapter index for your system. [Sparse RT](docs/viewer.md#sparse-rt) is the default pipeline for scenes, at 1280 × 800 with KRU Performance. It starts at a 2 × 4 ray grid, refines to 2 × 2 with headroom and falls back to 5 × 4 when frames exceed 16.67 ms.

## Build on Linux

Use CMake 3.25 or later, Ninja, a C++23 compiler, Python 3, the Vulkan 1.4 headers and loader, GLM and Slang with SPIR-V support. Put `slangc` on PATH, set VULKAN_SDK or pass `-DSLANGC=/path/to/slangc`. SDL3 is required for the viewer. Set `-DVERA_VIEWER=OFF` for a headless build. Install zlib development headers for compressed packs.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
build/vera-viewer --scene build/route.vera
build/vera-viewer --scene build/route.vera --rt 15 --preset native
```

The demo route uses only the Python standard library. For conversion or the larger workloads, make a virtual environment and install `tools/asset-requirements.txt`. Point CMake at that interpreter to include the import tests. See [asset conversion and streaming](docs/assets.md), [Windows compilation](docs/windows.md) and [viewer controls](docs/viewer.md).

## Investigate a slow view

Vera tests cutout coverage and depth before lighting by default. `--forward` enables the original forward pass. `--deferred` uses a 32-bit visibility buffer and reconstructs surface attributes from the winning primitive. Glass renders after opaque shading.

In the viewer, use Tab to fly, right mouse to look, WASD to move and F6 to print the camera arguments. Pause with Space. The four number keys toggle ray-query effects on a ray-capable renderer. The title's GPU value includes the entire GPU frame and the output blit.

```sh
build/vera-bench --scene build/route.vera --width 1280 --height 720 \\
    --eye 4.9 3.6 -117.8 --target 5.21 3.55 -119.42 --time 24 \\
    --rt 15 --fixed --warmup 120 --frames 360 --csv build/foliage.csv
python3 tools/foliage.py --images --out build/leaf-comparison
```

The comparison script replays a tree and a street with rasterization and full-rate ray queries. It checks that detail has settled and reverses the order of the shading paths between rounds. All six GPU timing fields and every frame interval are retained in the CSV.

## Measure throughput

```sh
build/vera-bench --verify --path all
build/vera-bench --gate --path all --frames 5000 --warmup 500 --repeat 3
build/vera-bench --path auto --calibrate --cache build/grid.vkc --gate
build/vera-bench --scene build/route.vera --all-effects --frames 50 --warmup 10 --width 640 --height 360
```

The grid tests draw one million visible triangles in a single mesh and in 1,000 separately transformed objects. IDs and changed depth are checked in a separate capture run. Offscreen throughput divides completed frames by wall time. GPU timestamps include commands executed on the GPU. CPU time covers frame preparation and submission after waiting for a free slot. CPU and GPU times overlap. The interval between consecutive GPU completions can include queue starvation and host delays. None of these measures isolated PCIe link latency or input-to-display latency.

The full suite scores five separate ten-second segments on three disk-backed datasets at 3440 × 1440. Use [the benchmark guide](docs/benchmark.md) to generate the packs and run the matrix. A full generation requires over 322 GiB free. Run `tools/qualify.py --dry-run` to inspect commands without generating data. The synthetic profiles scale world extent and texture payload. One camera lap samples the first district. `vera-stream` measures storage reads and decoding separately.

## Embed the library

```cpp
#include <vera/vera.hpp>

int main() {
    auto config = vera_default_config();
    config.scene = "build/route.vera";
    config.flags |= VERA_ENABLE_RT | VERA_COMPACT;
    vera::Renderer renderer(config);
    auto frame = vera_default_frame();
    frame.work = VERA_WORLD;
    frame.effects = VERA_SHADOW | VERA_REFLECTION | VERA_AO | VERA_GI;
    frame.budget_ms = 1000.0f / 120.0f;
    auto ticket = renderer.render(frame);
    auto metrics = renderer.wait(ticket.value);
    return metrics.upload_failures ? 1 : 0;
}
```

A null `VeraConfig.host` creates a private Vulkan instance and device. To share a device, supply `VeraBackend` with the live handles, a graphics and compute queue with timestamps, and the capabilities **enabled** when creating that device. Vulkan 1.4, mesh shaders, shader objects, dynamic rendering, synchronization2, timeline semaphores, maintenance4 and shader demotion are required. Ray tracing also requires acceleration structures, buffer device address, deferred host operations and `VK_KHR_ray_query`. Primitive ID verification and the deferred path require geometryShader. The default path can use direct draws if indirect capabilities are absent.

The opt-in `VERA_SER_*` and `VERA_RAYGEN` flags additionally require NVIDIA hardware reporting the reorder hint, `VK_KHR_ray_tracing_pipeline` and `VK_NV_ray_tracing_invocation_reorder`. A host device must enable both features and advertise `VERA_CAP_SER_NV` alongside the ray-query and deferred capabilities. These experimental kernels are excluded by default. Configure with `-DVERA_SER=ON` to build them. Compute stays active unless an application selects a raygen flag or the benchmark selects a mode such as `--ser surface`.

Serialize calls on each renderer. Vera can submit to an exclusively assigned queue. For shared queues, supply a synchronous callback that submits the batch under the application's queue lock. Keep borrowed handles alive until Vera is destroyed. `VeraTicket.complete` is a timeline semaphore and `value` identifies the completion. Three slots are available. Wait or collect metrics before reusing a ticket's slot, and finish external reads before reuse. The ticket image is in transfer source layout. Supply a matching transfer-destination image on the same queue family plus binary synchronization for presentation. The [C host test](tests/host.c) and [viewer](tools/viewer.cpp) show both paths.

The four effect arrays are ordered shadows, reflections, ambient occlusion and diffuse GI. A positive frame budget allows adaptation within configured limits. Zero fixes maximum quality. Higher priority preserves a rate longer. `VERA_AUTO` currently calibrates grid paths only, and only on frames carrying `allow_calibration`. A cache file enables persistent pipeline data and calibration profiles keyed by device, driver, shader version, workload and output size.

### Live asset imports

For an editor, set `VERA_LIVE_ASSETS` at renderer creation. Ordinary packs then use shaders that can read newly introduced materials. Voxel and streamed worlds also support the live API. Keep calls serialized with frame submission. A minimal host can follow [the live asset test](tests/live_assets.cpp).

1. Run `python3 tools/asset_progressive.py model.glb /path/to/new/empty/directory` with the converter dependencies installed. Each published pack is immutable. The converter emits a whole-model preview, an intermediate revision and a final streamable pack. It supports glTF, GLB, OpenUSD, MaterialX and Vera input.
2. Call `submitAsset(id, revision, pack, matrix, openAlone)` with a nonzero placement ID, increasing revision and optional row-major affine transform. Poll `assetStatus(id)` **before** choosing the frame camera. When the revision is ready the next frame uses the same geometry for visibility and lighting. Keep submitting frames while pending. Retain the old view until the first ready revision of an open-alone request.
3. After successful conversion and final readiness, call `commitAsset(id)` once. Until then `cancelAsset(id)` restores the previous placement or scene, including after a reported error. The host can transform or remove committed placements and control individual parts through `vera_asset_actor_*`. Keep the committed pack readable for streaming. `clearAssets()` returns to the original world.

Fine detail is requested by camera distance. Each refresh admits up to 8 MiB of new pages, reduced to 1 MiB when GPU time exceeds the requested frame budget. One oversized page may proceed to avoid starvation. The limits govern page reads. GPU acceleration builds, copies and driver allocations can still cause frame spikes. The pack and voxel paths prepare combined geometry on workers, including CPU-sampled live animation. Stage placements reuse pages and ray structures across transform edits.

Run `ctest --test-dir build -R 'live-assets|live-mixed|assets_progressive|assets_stream' --output-on-failure`. With the Khronos validation layer available, set `VERA_TEST_VALIDATE=1` for the live tests. These fixtures are synthetic and need no production dataset.

## Scope

- [Lighting and materials](docs/lighting.md) cover the 41 OpenPBR inputs, analytic approximations, stochastic local lighting, cached shadow pages, hybrid refraction and inline ray queries. Input sensitivity tests do not establish complete OpenPBR conformance.
- [KRU reconstruction](docs/reconstruction.md) filters exposed linear HDR color before tone mapping. It uses camera reprojection by default, accepts [application-supplied object motion](docs/reconstruction.md#optional-object-motion), and generates internal motion vectors for skinned and morphing actors when no host motion image is supplied. Automatic preset selection and an FSR 2 quality comparison remain open.
- The importer samples static animation at a chosen pose, expands instances, and imports skinned and morphing glTF nodes as actors. MaterialX support covers a subset of graphs. Live graphs use a bounded Slang evaluator. Arbitrary shader generation, full USD fidelity, ray-denoised and ray-generation actor paths remain open.
- Streaming keeps a coarse world and prepares replacement snapshots in workers. Fine detail can pop in. Asset budgets exclude some transient copies, driver allocations and render targets. GPU acceleration structure builds, driver allocation locks and cache updates can still cause hitches. This version offers no hard real-time guarantee.
- The general scene path uses indexed clusters with frustum culling, optional atomic compaction, and forward or deferred shading. Mesh shaders and shader objects are benchmark alternatives on the grids. General meshlet rendering, depth-pyramid occlusion and comprehensive architecture tuning remain future work.
