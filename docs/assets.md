# Vera asset processing and streaming

The default route uses only the Python standard library. The C++ reader uses zlib when available. Pass `--raw` when targeting a build without zlib.

```sh
cmake --build build --target vera_route vera-stream
build/vera-stream build/route.vera
python3 -m venv .venv
.venv/bin/python -m pip install -r tools/asset-requirements.txt
.venv/bin/python tools/assets.py convert model.glb build/model.vera --seconds 0.5
.venv/bin/python tools/assets.py convert model.glb build/model.vera --bake-pose --seconds 0.5
.venv/bin/python tools/assets.py convert scene.usda build/scene.vera
.venv/bin/python tools/assets.py convert glass.mtlx build/glass.vera
.venv/bin/python tests/assets_import.py -v
```

Use trusted local scenes. The converter follows local image references and uses the installed USD asset resolver. Run from the source tree so the processor can read the material layout from `include/vera/material.hpp`. The runtime only needs the resulting binary pack. Artifacts are written to a temporary file alongside the destination and renamed into place after every tile succeeds.

## Source coverage

- **glTF 2.0 and GLB.** The default scene resolves hierarchical transforms, embedded or external buffers and images, interleaved and sparse accessors, triangles, strips and fans. Meshes used by several nodes and `EXT_mesh_gpu_instancing` placements are expanded into world coordinates, since a pack has no instance records. `MSFT_lod` levels fill the three pages of a tile. See [levels of detail and instancing](#gltf-levels-of-detail-and-instancing). Static nodes sample the first animation at the requested time for translation, rotation and scale. Skinned nodes and meshes with morph targets become actors; see [skinned meshes and morph targets](#skinned-meshes-and-morph-targets).
- **Material conversion.** Import base color, alpha, a base texture, UV selection and texture transform, metalness, roughness, emission and factors for volume, transmission, IOR, specular, clear coat, sheen, iridescence, anisotropy and dispersion. Other texture channels produce diagnostics. These mappings are approximations. Texture filtering uses bilinear repeat. glTF attenuation distances in metres become centimetres in the material record.
- **OpenUSD.** The offline USD runtime composes the stage, follows instance proxies, applies transforms, stage units and up axis, resolves face subsets, and reads indexed UVs and normals at pose time. Convex polygons use fan triangulation. UsdPreviewSurface and OpenPBR UsdShade bindings are supported. Subdivision evaluation, point instancers and arbitrary shader implementations are outside this converter.
- **MaterialX.** Load OpenPBR constants and connected base-color graphs. Standalone documents produce a row of reference panels. Static UV, image, checkerboard, extract, basic arithmetic, mix and clamp graphs bake at import. Animated time, frame, view direction and facing ratio can drive a bounded program of up to 16 operations, evaluated by Slang. Live destinations are base weight and color, specular weight and roughness, coat and fuzz weights, emission luminance and color. Unsupported graphs report errors. Graph partitioning uses dependency rules. Hardware-specific selection between equally faithful baked and compiled variants remains unimplemented.

### glTF levels of detail and instancing

glTF has no Khronos extension for levels of detail. Vera reads the two vendor extensions in common use, `MSFT_lod` and `EXT_mesh_gpu_instancing`, on both import paths. Nodes named in an `MSFT_lod` `ids` list are drawn only as lower levels of their owner, under the owner's parent and with the owner's placements.

**Packs (`assets.py convert`).** A tile has three pages and no instance records.

- A node with `MSFT_lod` becomes one tile. The detail page holds the node, the coarse page its lowest level and the middle page the level halfway down the list. An authored coarse level of more than 4,096 triangles is replaced by the usual box, because coarse pages stay resident.
- A material with `MSFT_lod` on a node without node levels gives the same geometry three times with the highest, next and lowest material.
- `MSFT_screencoverage` is not used. Packs switch pages by the renderer's own distance rule.
- Each `EXT_mesh_gpu_instancing` placement becomes its own tile.

**Streamed scenes (`vera-stream prepare`, or `--scene model.glb`).** `tools/gltf_stream.py` writes the same cache as the [USD importer](usd.md) and reuses its stand-in and impostor code. Instances stay instances.

```sh
build/vera-stream prepare model.glb build/model/scene.vera
build/vera-viewer --scene build/model/scene.vera
build/vera-viewer --scene model.glb --scene-cache build/model/scene.vera
```

- Each mesh is stored once as prototype pages. Every node that uses it, and every `EXT_mesh_gpu_instancing` placement, is one transform in the instance file.
- A cell shows either its stand-in or its instances. The stand-in is the lowest `MSFT_lod` level under every placement. Levels between the highest and the lowest are not used, because a cell has two states.
- `MSFT_screencoverage` sets the switch. The value below which the lowest level is meant to appear is read as the share of the view height covered by the object's bounding sphere, and converted to the cell's error at a view 1,080 pixels tall. The full mesh therefore stays up through the range meant for the skipped middle levels. A cell switches as a whole, so placements are split into cells that are small beside the switching distance. The last value, below which nothing should be drawn, is ignored. Stand-ins are always drawn.
- Without `MSFT_lod` the stand-in is a reduction of the mesh, as for USD. It uses the lowest material level if the materials carry `MSFT_lod`.
- When there are too many copies to keep the stand-in for each one within the budget of two million resident triangles, prototypes with at least eight placements fall back to the crossed-card impostors used for the island, and others to a further reduction.
- Surfaces carry base color only. A base texture is kept when the UVs stay inside it, and sampled into vertex colors when it tiles. `MASK` materials become cutouts. Blended materials draw opaque. Stand-ins use vertex colors. Use a pack when the other material inputs matter.
- Perspective cameras are exported by name. One animation pose is cached, at `--seconds` when the importer is run directly. This importer needs the same Python packages as the USD one, including `usd-core`.

`ctest -R gltf-stream` builds two small scenes, checks the records and renders them.

### Skinned meshes and morph targets

A glTF node with a skin, or a mesh with morph targets, is written as an actor instead of a static tile. A pack containing actors uses version 3 and appends an actor table after the tiles; packs without actors stay at version 1 (or 2 for profiles), and older readers reject version 3. Each actor stores its bind-pose geometry, up to four joint influences per vertex (unnormalised weights are renormalised; `JOINTS_1` and `WEIGHTS_1` are reported and dropped), morph targets with default weights, the skeleton hierarchy with inverse bind matrices, and every node animation clip for translation, rotation, scale and weights. Limits are 256 joints and 64 targets per actor; the converter reports an error when exceeded. Actor records are read with the coarse world and remain resident, and their bytes count against the asset budget.

`--bake-pose` samples the first clip at `--seconds` instead and writes static tiles, producing a version 1 pack. Without it, `vera-stream` lists the actors in a pack. Raster rendering deforms actors on the GPU before drawing them in the visibility, depth prepass, sun shadow map and cube probe passes, plays the first clip at `VeraFrame.seconds`, and supports cutout and transmissive materials. Morph target position and normal deltas are applied in bind space before skinning; blended skin normals use the upper 3×3 matrix and are renormalised, which is exact for rigid joints and approximate under non-uniform scale. Actor-only packs with no static tiles render too. Full-rate and sparse ray tracing build one updatable BLAS per actor and a combined TLAS with the static instances first and actor instances after; `VERA_ACTOR_BLAS=refit|rebuild` selects the update policy (default periodic rebuild) and the cost is reported in `ray_build_ms`. Sparse RT, night point lights, compact-hit coherent kernels, ReSTIR GI/DI and independent AO accept actor packs; sparse and coherent reprojection use the internal motion image for actor receivers. With KRU temporal reconstruction, Vera generates internal object-motion vectors for actor pixels from the previous deformed pose unless the host supplies a motion image; `VERA_ACTOR_MOTION_RESET=1` restores the old reset-every-actor-motion behavior for comparison. Ray denoising (`VERA_DENOISE_RT`, `--denoise`) accepts actor packs: the coherent actor kernels write the deformed normal and depth to the ray guide with a `0x8000 | ID` surface key, so the spatial filter only smooths an actor against the same actor material, and KRU then reprojects actor pixels with the internal motion image or drops their history after `vera_actor_reset_history`. Actor or static material IDs beyond 15 bits stay unfiltered. Replay-guidance ray generation still rejects actor packs. `ctest -R 'actor-|assets|motion-vectors'` covers the pack reader, the C++ pose evaluator, the GPU deform pass against the CPU reference, raster renders against `--bake-pose`, full-rate and sparse daylight/night RT renders, ReSTIR actor paths, analytic motion vectors, KRU actor motion tests, and denoised daylight/night actor renders (`actor-denoise`).

Host applications control actors through the additive C ABI in `include/vera/vera.h`: `vera_actor_count`, `vera_actor_info` (name, joint, target and clip counts in `VeraActorInfo`), `vera_actor_play`, `vera_actor_set_joints`, `vera_actor_set_weights`, `vera_actor_set_transform`, `vera_actor_set_visible` and `vera_actor_reset_history`; the C++ `Renderer` exposes matching wrapper methods. `vera_actor_set_joints` takes **global joint transforms in world space, row-major, in the skin joint order** and Vera applies each joint's inverse bind matrix. `vera_actor_set_weights` takes morph weights in target order. Host joint and weight overrides persist across frames until changed or cleared by `vera_actor_play`; `vera_actor_play` selects a built-in clip at `VeraFrame.seconds + start_seconds`, wrapping within the clip's `[first key, last key]` span when `loop` is nonzero and clamping at the last key otherwise. Passing `VERA_ACTOR_CLIP_NONE` as the clip clears the overrides and returns to the rest pose with default morph weights; it works on every actor, including actors without clips. `vera_actor_set_transform` sets a root transform applied after the pose: a row-major affine 4x4 matrix with translation in elements 3, 7 and 11 and a last row of `0 0 0 1` (identity by default; normals use its linear part, so prefer rotation, translation and uniform scale). `vera_actor_set_visible` hides an actor from raster, shadows, motion vectors and ray queries (its TLAS instance keeps a zero mask) until shown again. `vera_actor_reset_history` drops temporal history (KRU, sparse reuse and ReSTIR) on the next frame and rebuilds the actor BLASes instead of refitting them; call it after a teleport or an abrupt pose cut. History is shared, so the reset covers the whole frame. It replaces the `VERA_ACTOR_MOTION_RESET` debug variable, which still forces a reset on every frame. With actors, ReSTIR GI history requires at most 2048 static and 2048 actor materials and ReSTIR DI history at most 32768 of each, so packed material keys never collide. Invalid actors, clips, counts and non-finite inputs return 0 and set `vera_error()`. Existing API structs are unchanged, so `VERA_ABI_VERSION` stays 1.

### Alpha cutoff

Slot 67 holds the alpha cutoff. A positive value is a cutout threshold, a negative value selects stochastic opacity, and zero states that no sample can be rejected. The packer writes zero whenever the opacity meets the cutoff and the base texture, if any, is fully opaque at that level of detail. This includes ordinary opaque glTF and USD materials, which otherwise arrive with a negative cutoff. The renderer then [skips the coverage test](rendering-pipeline.md#alpha-and-glass) for those materials in raster passes and ray queries without inspecting texels at load. Packs written before this change keep their stored values until they are converted again.

### Bistro material planes and residency

The [Bistro converter](bistro.md) writes a paired texture layout. Material slot 71 selects no graph at zero, a MaterialX block at positive values, or a second linear RGBA8 plane at −1. The detail plane follows exactly width × height base-color texels. It carries tangent-space normal XY along increasing U and V, roughness, and metalness. Padding to the next 256-texel boundary comes after both planes. The loader checks both ranges before publishing a snapshot.

Set `VERA_RESIDENT` or `assets::Budgets::resident` to read and validate only the finest pages during startup. The permanent snapshot stays pinned, with streaming and eviction disabled. This opt-in mode requires enough space for the full asset and fails on a budget violation. The normal streaming mode is unchanged.

## Test profiles

Each profile district contains one room, 32 street tiles and 48 forest tiles. The ground and foliage use 128 distinct 2048 × 2048 RGBA maps. Each district contributes 2 GiB of raw high-resolution texels in addition to geometry, metadata and lower levels. The packs require real disk space. The optional commands below create the smallest benchmark pack and only estimate the other two.

```sh
.venv/bin/python tools/assets.py route build/small.vera --profile small --workers 8
.venv/bin/python tools/assets.py route build/large.vera --profile large --estimate
.venv/bin/python tools/assets.py route build/massive.vera --profile massive --estimate
build/vera-stream build/small.vera
```

Remove `--estimate` to generate 64 or 256 GiB of raw textures on a volume with room for the additional assets. Each successive 50-second camera lap visits the next district 300 metres farther along the negative Z axis. Use `--time 50` in the benchmark to start in the second district. A short run can exercise a small working set even on the biggest pack.

Use `--workers 1` through `--workers 12` to tune generation. The default is serial. The parallel writer queues at most one tile per worker and writes finished pages in deterministic order. Both paths produce the same bytes. Generation time includes buffered writes and can exclude some disk writeback.

The standalone `vera-stream` sweep deliberately waits for the disk worker at twelve viewpoints in each district. This isolates streaming throughput from rendering. Pass a second argument to limit the district count. Compare unique page bytes with requested bytes and Linux process storage reads. Warm cache hits can give zero storage traffic. Only claim a beyond-RAM sweep if the distinct working set exceeds physical RAM and storage counters confirm actual reads. Peak asset bytes count the live CPU payload including permanent proxies. They exclude temporary decoding, frame references, renderer allocations and OS cache.

For a faster Linux storage and decoder check on a machine with 128 GiB of RAM, first generate the massive pack and then run

```sh
build/vera-stream build/massive.vera --sequential --cold-file --prove-gib 128 > build/sweep.csv
```

The sequential test reads each page in file order, checks that byte ranges are contiguous, validates the decoded scene and sums all texels using bounded buffers. It skips camera-driven scheduling and GPU rendering. Before timing, `--cold-file` syncs the selected file and asks Linux to discard its cached pages. This request is advisory and applies only to that file. `--prove-gib N` stops at the first district where both unique payload bytes and the process's Linux `read_bytes` counter delta strictly exceed N GiB. The command fails if either threshold is missed. Omit the threshold to read the entire pack. Each CSV row contains cumulative measurements.

## Runtime behavior

Each tile has three independent pages with local indices, packed 36-byte vertices, 72-float materials and aligned RGBA texels. The coarse page is pinned. Fine pages contain complete geometry and textures. Imported large meshes currently use bounding boxes for their permanent proxies. Their intermediate and finest levels differ primarily in texture resolution. The procedural route also varies geometry.

The worker predicts camera position, sorts nearby requests and admits detail while allowing room for overlapping snapshots, decompression and the device storage buffer limit. It publishes an immutable scene only after all selected pages validate. Rendering can continue on the previous snapshot while reads are pending. Release old snapshots when uploads finish. Assembly currently copies unchanged geometry into a new contiguous batch and can become the limiting cost on large worlds. The configured cache bounds cover scene payloads, with separate space required for GPU acceleration structures, in-flight copies and host allocations.
