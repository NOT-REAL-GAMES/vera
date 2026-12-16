# Vera asset processing and streaming

The default route uses only the Python standard library. The C++ reader uses zlib when available. Pass `--raw` when targeting a build without zlib.

```sh
cmake --build build --target vera_route vera-stream
build/vera-stream build/route.vera
python3 -m venv .venv
.venv/bin/python -m pip install -r tools/asset-requirements.txt
.venv/bin/python tools/assets.py convert model.glb build/model.vera --seconds 0.5
.venv/bin/python tools/assets.py convert scene.usda build/scene.vera
.venv/bin/python tools/assets.py convert glass.mtlx build/glass.vera
.venv/bin/python tests/assets_import.py -v
```

Use trusted local scenes. The converter follows local image references and uses the installed USD asset resolver. Run from the source tree so the processor can read the material layout from `include/vera/material.hpp`. The runtime only needs the resulting binary pack. Artifacts are written to a temporary file alongside the destination and renamed into place after every tile succeeds.

## Source coverage

- **glTF 2.0 and GLB.** The default scene resolves hierarchical transforms, embedded or external buffers and images, interleaved and sparse accessors, triangles, strips and fans. Instances share authoring data and are expanded into world coordinates. The first animation is sampled at the requested time for translation, rotation and scale. A pack stores one pose. Skinning and animated morph weights require a separate deformation path.
- **Material conversion.** Import base color, alpha, a base texture, UV selection and texture transform, metalness, roughness, emission and factors for volume, transmission, IOR, specular, clear coat, sheen, iridescence, anisotropy and dispersion. Other texture channels produce diagnostics. These mappings are approximations. Texture filtering uses bilinear repeat. glTF attenuation distances in metres become centimetres in the material record.
- **OpenUSD.** The offline USD runtime composes the stage, follows instance proxies, applies transforms, stage units and up axis, resolves face subsets, and reads indexed UVs and normals at pose time. Convex polygons use fan triangulation. UsdPreviewSurface and OpenPBR UsdShade bindings are supported. Subdivision evaluation, point instancers and arbitrary shader implementations are outside this converter.
- **MaterialX.** Load OpenPBR constants and connected base-color graphs. Standalone documents produce a row of reference panels. Static UV, image, checkerboard, extract, basic arithmetic, mix and clamp graphs bake at import. Animated time, frame, view direction and facing ratio can drive a bounded program of up to 16 operations, evaluated by Slang. Live destinations are base weight and color, specular weight and roughness, coat and fuzz weights, emission luminance and color. Unsupported graphs report errors. Graph partitioning uses dependency rules. Hardware-specific selection between equally faithful baked and compiled variants remains unimplemented.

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
