# Lighting and material checks

The renderer takes one immutable geometry snapshot for all of a frame’s passes. Opaque and cutout materials draw first. Transmission uses the copied opaque color and depth, with a world-space cube probe for offscreen surfaces. All positions, traced distances and probe extents are in metres.

## Run the checks

On Linux with the Khronos validation layer available, run the following after building with tests enabled. The two test executables take an optional physical device index.

```sh
VERA_TEST_VALIDATE=1 build/vera-host-test 0
VERA_TEST_VALIDATE=1 build/vera-lighting-test 0
VERA_TEST_VALIDATE=1 ctest --test-dir build -R restir --output-on-failure
build/vera-bench --scene build/route.vera --all-effects --width 640 --height 360 --frames 50 --warmup 5 --csv masks.csv
```

The host test uses the public C API, a dedicated queue and a shared queue callback. It checks image handoff, pixel equality, timeline completion, expired tickets and continued host use after guest teardown. The Linux lighting test uses real Vulkan ray queries and requires RT support. CTest skips it on devices missing the optional RT features.

The lighting test places a blocker halfway to a lamp. It checks one hit and one miss against both the raster atlas and the acceleration structure, then checks the exit normal and distance. The first view refreshes 96 shadow faces. A static repeat refreshes zero. Moving by one light row refreshes 12.

A second pair of quads tests a cutout beneath a solid surface. Rays at the two texel centres and the filtered alpha threshold exercise automatic opaque hits, shader-accepted hits and rejected candidates. The fixture checks that both geometry ranges retain the original triangle IDs and an unrelated solid surface cannot end a glass boundary search.

The compute fixture compares 41 changes against one layered reference material. It varies one component of each OpenPBR input and checks for a finite change in radiance or coverage. Separate checks cover air-to-glass reflectance, attenuation at one and two transmission depths and the sample counts for a fully covered 4 × 4 tile. These are sensitivity and regression checks. Full reference-image conformance and energy conservation across parameter ranges remain unverified.

## Effect controls

Set `VERA_ENABLE_RT` on the device configuration to enable acceleration structures and ray queries. Combine the following flags in `VeraFrame.effects`. Zero selects raster lighting. A request for ray queries on a device created without them returns an error.

On the coherent full-rate path, the AO and diffuse GI effects use the same hit. `VERA_INDEPENDENT_AO` restores the dedicated AO query. `VERA_RESTIR_GI` enables [experimental GI reservoirs](rendering-pipeline.md#experimental-restir-gi) with the shared ray. `VERA_RESTIR_FAST` uses the smaller [2 × 2 history](rendering-pipeline.md#fast-restir-gi). `VERA_REFERENCE_RT` selects fragment lighting. Set at most one of these flags in `VeraConfig.flags`. Check `vera_full_rate_gi(renderer)` or `Renderer::fullRateGI()` after creation to detect fallback. This reports the configured full-rate shader. Masks and adaptive rates still decide which shader runs each frame.

| Flag | Bit | Fresh samples per fully covered 4 × 4 tile at the Balanced minimum | Fallback |
| --- | ---: | ---: | --- |
| VERA_SHADOW | 1 | 4 | Directional shadow map, daylight contact shadows and local depth pages |
| VERA_REFLECTION | 2 | 4 | World-space cube probe and roughness-weighted indirect light |
| VERA_AO | 4 | 1 | Near-field depth occlusion in daylight, otherwise unit visibility |
| VERA_GI | 8 | 1 | Shadowed probe in daylight, otherwise sky irradiance |

Samples rotate through pixel positions in 2 × 2 or 4 × 4 tiles. Coverage gaps, alpha rejection and partial tiles can skip a scheduled location. Only fully covered tiles have the specified counts. The rate controls set the fraction of scheduled pixels. One shadow sample can trace a sun ray and a local-light ray. A solid glass pixel on the reflection schedule can trace an extra boundary ray. Generated rays, scheduled positions and visible contributions are different quantities.

## Sparse daylight lighting

With `VERA_DAYLIGHT` and either deferred visibility or a depth prepass, Vera runs [a sparse lighting pass](../shaders/indirect.slang) when any effect is disabled or sampled below full rate. It uses the current camera depth. Plain forward rendering lacks this depth input and retains the sky and unit visibility fallbacks. Fully sampled frames bypass the pass.

Each 4 × 4 block shares a depth and a lighting estimate. Two rings of six depth samples estimate short-range occlusion. Eight steps toward the sun supplement the shadow map near contacts. Twelve cosine-weighted directions sample a shadowed cube probe for more distant radiance. A transparent probe background lets the shader recover the analytic sky for open directions. The fixed far-field gain of 0.68 limits excess light when a single probe cannot see local blockers.

The pass stores square-root encoded radiance, occlusion, depth and sun visibility in an R32G32_UINT image. At 3440 × 1440 this takes 860 × 360 × 8 bytes before alignment. [The lighting shader](../shaders/lighting.slang) reconstructs each pixel from four neighbors with similar depths. A scheduled ray overrides that effect's approximation. The sample pattern rotates only with temporal filtering. No additional history buffer is required.

This two-range approximation has no directional hierarchy of radiance cascades. Thin occluders can disappear between samples. Offscreen contacts and depth discontinuities remain difficult, and the cubemap can change visibly when the camera moves more than ten metres from its centre. The original exposure and tone mapping are unchanged.

## Full-rate daylight ray queries

On deterministic geometry, the renderer may group all opaque triangles and all cutouts into two contiguous ranges. The raster, shadow, culling and ray paths share the reindexed geometry. The original scene is immutable. Stochastic alpha and transmission keep their original primitive IDs for reproducible coverage.

For deferred daylight with mask 15 and four 100% rates, a shader variant skips unused material code when the scene has no live graphs, coat, fuzz, thin film, transmission or subsurface scattering. Fixed full-rate frames using this variant can skip a cube refresh. Returning to a mode that needs the probe refreshes it if it became stale. The sun depth map remains available for hit shading.

For the current [coherent compute path](rendering-pipeline.md), eligible resident NVIDIA scenes use 32-byte triangle records. The reference fragment path uses 64-byte records. Both can use the same hardware-filtered sRGB array with one 1024 × 1024 layer per material. At least half the materials must use that texture size and both allocations must fit the scene budget. Primary alpha coverage remains explicit. The compact ray path tests filtered array alpha at a cutoff of 0.5. Other supported reference materials use the packed source. If the cache cannot fit, rays use the ordinary vertex and index buffers. Bistro cache cost is about 614 MiB in compact mode or 701 MiB in reference mode. [Full-rate comparison and query counters](../results/coherence/README.md).

## Opaque visibility

Forward shading and the deferred shader in `shaders/deferred.slang` share the same material and lighting code. The deferred path first writes triangle IDs into an R32_UINT image cleared to `0xffffffff`. Glass and rejected alpha samples leave the visibility image untouched. A full-screen triangle then shades the visible samples using the original vertex and index buffers. The shader solves for perspective-correct barycentric weights in clip space and computes a tangent from each triangle's UVs, so it needs no derivatives across triangle edges. Glass stays in the forward pass.

For indirect cluster draws, compile both visibility stages with `VERA_CLUSTER_IDS=1` and set `firstInstance` to `firstIndex / 3`. Each draw starts its own primitive counter. Adding this base preserves the original triangle ID when culling reorders the draws. The visibility pass requires `geometryShader` for fragment primitive IDs and the indirect variant needs `drawIndirectFirstInstance`.

### Compare the three paths

With NumPy installed and the synthetic route built, run the following from the source tree.

```sh
python3 tests/compare_shading.py --out build/shading-check
python3 tests/compare_shading.py --times 12 --masks 15 --compact --width 1280 --height 720
```

The first command compares depth prepass and deferred rendering against forward at 0, 12, 24, 35 and 45 seconds, using masks 0 and 15. It saves RGB8 images, CSV diagnostics and absolute differences amplified eight times. Use `--masks 0` on a raster-only device. The script requires a stable detailed scene revision, matching effect rates and zero missing pages. Increase `--warmup` if the streamer is still loading. Each comparison fails if mean RGB8 error exceeds 0.1 or more than 0.25% of pixels differ by over eight levels in any channel. These are regression tolerances for this route.

Identical images are possible, but differences can occur at equal depth. Forward and visibility draws with a strict less-than test keep the first fragment on a tie. A prepass followed by equal-depth shading can keep the last. Deferred shading also computes interpolation and tangents independently of the rasterizer, so rounding can change which side of a texture, shadow or ray intersection boundary a pixel samples. The cube probe uses a fixed lighting seed so asynchronous load timing does not change its radiance.

## Implementation boundaries

- The fragment shader shares one stochastic light selector between raster and RT visibility. It samples one of up to four nearby procedural street lamps based on distance and projected irradiance. Each lamp has a six-metre radius. The optional temporal reconstruction pass filters the final image. The separate night path accepts point-light lists and optionally reuses light samples.
- The local shadow atlas holds 16 lights with six 128 × 128 depth pages per light in a 768 × 2048 D32 image. It tracks eight adjacent world rows, culls shadow geometry in groups of 64 triangles and refreshes pages displaced by camera movement. Any geometry revision invalidates the entire atlas. Out-of-window lamps use unoccluded visibility. The sun has a separate depth map.
- The default RT snapshot owns one bottom-level structure and one top-level structure. They share scratch during construction. Vera releases scratch and temporary inputs after the build ticket completes. Runs of proven solid triangles use hardware opaque traversal. Other runs evaluate bilinear alpha coverage and transmission per candidate. Classification inspects at most 1,048,576 texels and uses at most 8,192 runs per snapshot. Shadow queries terminate at the first accepted hit. Other effects need the closest hit. Lighting uses one diffuse or specular bounce with simplified hit shading. Snapshot replacement rebuilds these structures. There is no incremental refit. [Compaction](experiments.md) runs automatically on the Linux RTX 4080 meshlet night profile. Two-BLAS layouts are opt-in trials.
- The material layout follows the [OpenPBR Surface 1.1.2 definition](https://github.com/AcademySoftwareFoundation/OpenPBR/blob/v1.1.2/reference/open_pbr_surface.mtlx). Transmission depth and subsurface radius use centimetres in the asset and metres in the shader. Thin-film thickness uses micrometres. The shader approximates the layered response with anisotropic GGX, a rough diffuse fit, wrapped subsurface lighting, a three-wavelength film model and single-scatter transmission.
- Refraction searches opaque camera depth, refines screen-space intersections and fades to the cube probe at the screen boundary. For scheduled RT reflections on solid glass, an extra query looks for the next triangle with the same material, computes distance through the medium and refracts at the exit. The red and blue rays share the green exit point. Open surfaces, nested media and adjacent objects sharing materials can give incorrect thickness. Internal reflection uses one bounce. Raster and unsampled rays estimate thickness from the opaque depth crossing and an angle-adjusted 10 cm cap.

## Clustered night lighting

Use resident assets, deferred shading and ray tracing, at fixed full rate or with sparse RT. Scenes with compact hit records (no transmissive surfaces or live graphs) shade lamps in the compute kernels, with every variant below. Other scenes, such as `route.vera`, shade them in the fragment path at fixed full rate: one lamp per pixel chosen from its grid cell, with a shadow ray, and no lamp sample at the diffuse hit. That path excludes sparse RT, `VERA_RESTIR_DI`, `VERA_DI_REFERENCE` and `VERA_RESTIR_FAST`. Unsupported configurations return an error.

Voxel worlds (`"voxels:<seed>"`) accept `VERA_POINT_LIGHTS` at full rate and with sparse RT, without the DI and GI resampling variants. Lamp positions are world coordinates in metres; the grid is anchored near the lamps so they stay precise far from the origin.

`vera_set_daylight(v, 1)` keeps the sun and the day sky and adds the lamps to them; `vera_set_daylight(v, 0)` selects night exposure, sky and moonlight. It switches at a frame boundary without recompilation and cuts temporal history. Packs start at night and voxel worlds start in daylight. Calling `vera_set_point_lights` without the creation flag returns an error on every scene kind. Existing daytime and route presets keep their defaults. The C++ interface accepts a span. The C functions are `vera_set_point_lights` and `vera_set_restir_di`.

```cpp
auto cfg = vera_default_config();
cfg.scene = "build/bistro/exterior.vera";
cfg.flags = VERA_ENABLE_RT | VERA_RESIDENT | VERA_DEFERRED | VERA_COMPACT |
            VERA_POINT_LIGHTS | VERA_RESTIR_DI;
cfg.width = 3440;
cfg.height = 1440;
cfg.temporal = 4;
cfg.jitter = 1;
vera::Renderer renderer(cfg);
const VeraPointLight lamps[] = {
    {{-8, 4, 3}, 10, {16, 8, 3}},
    {{-3, 4, 2}, 8, {4, 7, 13}}
};
renderer.setPointLights(lamps);
auto frame = vera_default_frame();
frame.work = VERA_WORLD;
frame.effects = 15;
auto first = renderer.render(frame);
renderer.setRestirDI(false);
auto second = renderer.render(frame);
renderer.wait(second.value);
```

`VERA_POINT_LIGHTS` enables the lamps and, on packs, starts with night exposure, sky and moonlight. Add `VERA_RESTIR_DI` at creation to allocate two 16-byte records per input pixel and prebuild both direct-light pipelines. Toggle at frame boundaries without recompilation. Disabling reuse at runtime keeps that allocation. Omit the flag at creation for the smaller memory footprint. `VERA_RESTIR_FAST` optionally resamples the shared diffuse bounce in either sampled mode. `VERA_DI_REFERENCE` requires shared GI and excludes `VERA_RESTIR_DI`.

Supply 0–65,535 lights in world metres. Each light has a center, positive finite radius and nonnegative linear RGB intensities. The tool format uses seven whitespace-separated numbers per line, with optional # comments. The integer light ID is the list index. A replacement copies the data, builds a new grid and retains earlier buffers for pending frames. Replacing the list, switching DI or cutting the camera resets history. The grid is intended for static rigs and occasional edits. Large or dense rigs can grow the 2 m cells to fit the memory budget. Every cell keeps all intersecting sources. The importance table assigns 10% of the probability to a uniform distribution to preserve support near cell boundaries.

For each lamp the shader multiplies its intensity by `saturate(1 - (d / radius)^4)^2 / (d^2 + 0.16)`. It estimates the selection weight from incident luminance and the receiver cosine. Each history record stores linear clip W, material ID, an octahedral normal, light ID, proposal count, age and normalization. Reprojection uses the previous jittered camera. Samples across a material mismatch, depth error above 1.5%, normal dot below 0.92 or age of 12 frames are rejected. History contributes at most six proposals from the reprojected pixel and four each from two neighbors. A blocked winner has zero weight in the next frame. Only the chosen lamp incurs a shadow test. Dynamic visibility, the short history and the screen-space filter can introduce bias, particularly near shadow edges.

At the diffuse hit Vera samples one additional point light using the hit's world-space cell and its own random stream. This includes offscreen emitters and surfaces. The contribution is shadowed and weighted by inverse selection probability before entering the shared GI path. The [pipeline guide](rendering-pipeline.md#local-light-at-the-diffuse-hit) describes material approximations and ray counts. The direct-light reference enumerates lamps only at the primary surface.

See [the current Bistro comparison](../results/night/bounce/README.md) for native captures with and without Fast GI, the [recorded light list](../results/night/bistro.lights) and the [earlier primary DI comparison](../results/night/README.md).
