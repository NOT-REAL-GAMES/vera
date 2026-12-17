# OpenUSD streaming

Vera can open a static `.usd`, `.usda` or `.usdc` stage directly. A separate importer composes the stage with OpenUSD and publishes a disk cache in groups. The C++ renderer and the portable cache have no Python or OpenUSD dependency during playback. The existing [offline converter](assets.md) continues to support the earlier asset formats. glTF files can be opened the same way, see [glTF levels of detail and instancing](assets.md#gltf-levels-of-detail-and-instancing).

## Open a stage on Linux

Run these commands from a Vera checkout with the viewer and `vera-stream` built. The importer needs Python, a C++17 compiler for the geometry kernels and the packages below. The optional Ptex helper also needs Git, CMake and libdeflate development files. Its build script downloads a pinned Ptex release into `.deps`.

```sh
python3 -m venv .deps/assets-venv
.deps/assets-venv/bin/python -m pip install -r tools/asset-requirements.txt
tools/build_ptex.sh
export VERA_USD_PYTHON="$PWD/.deps/assets-venv/bin/python"

build/vera-viewer --scene /path/to/island/usd/island.usda \
    --scene-cache build/island/scene.vera --camera shotCam --rt
```

Use the unpacked [Moana Island Scene](https://www.disneyanimation.com/resources/moana-island-scene/) with its original relative paths. Keep the original files and derived caches local and observe the [dataset license](https://media.disneyanimation.com/uploads/production/data_set_asset/4/asset/License.txt). Omit `--rt` for rasterization. On the first open, terrain and a temporary sea surface become navigable while the remaining groups are built. The importer replaces the sea with authored geometry when ready. Unconverted groups may be missing during startup.

Use **[** and **]** to cycle through cameras, **Tab** for free flight, **P** to pause detail streaming and **X** to evict detail. The complete cache keeps coarse geometry available across jumps. The camera list includes `beachCam`, `birdseyeCam`, `dunesACam`, `grassCam`, `palmsCam`, `rootsCam` and `shotCam`. For repeatable measurements see the [benchmark procedure](benchmark.md#moana-island-scene).

## Build once and play elsewhere

```sh
build/vera-stream prepare /path/to/island/usd/island.usda build/island/scene.vera
build/vera-stream inspect build/island/scene.vera
build/vera-stream export build/island/scene.vera build/portable/scene.vera
```

The optional `--preview` switch on `prepare` stops after the first navigable preview. Rerun without it to resume. The importer checkpoints completed groups. Reopening the source validates the manifest, the USD version and the size and modification times of recorded dependencies. After installing Ptex support, use a fresh cache path to guarantee texture conversion.

Export requires a complete cache and a new destination. Copy the entire export directory. On a machine such as the Steam Deck, select the desired GPU and run the viewer against the exported file.

```sh
./vera-viewer --scene portable/scene.vera --camera shotCam \
    --sparse-rt 2x4 --budget 16.67 --ram-mib 2048 --vram-mib 1024
```

The memory arguments apply to scene residency. Leave room for the importer on the build machine, render targets, other GPU resources and the operating system. The 16.67 ms argument is a sampling target. Actual frame rates depend on the view, hardware and streaming activity.

## Cache and library interfaces

By default the importer creates `.vera-cache/<source filename>.vera` next to the stage. Set `--scene-cache` to move it to writable storage. The `--cache` calibration option is independent. The `VERAAS03` manifest references adjacent files sharing its full name.

| Suffix | Contents |
| --- | --- |
| `.geo` | Indexed mesh pages with positions, normals, baked color and texture coordinates |
| `.inst` | Prototype page indices and affine transforms grouped by spatial cell |
| `.tex` | sRGB RGBA8 texture pages with edge gutters |
| `.sky` | Optional visible and lighting environments |
| `.state`, `.lock` | Local importer journal and lock, excluded from export |

Pass a stage or cache path as `VeraConfig.scene`. Use `vera_create_scene` for an explicit cache and initial camera. `vera_scene_status` exposes conversion progress and residency. Enumerate cameras with `vera_camera` and switch with `vera_select_camera`. The C++ wrapper exposes the same operations through `Renderer`, `sceneStatus()`, `camera()` and `selectCamera()`.

To use an external importer installation, set `VERA_USD_IMPORTER` to the path of `usd_stream.py` and `VERA_USD_PYTHON` to its interpreter. `VERA_USD_GEOMETRY` and `VERA_PTEX_LIBRARY` can point to prebuilt native importer helpers.

## Fidelity

- One composed pose at USD default time is cached. World transforms convert the authored units and up axis to meters and Y-up. Perspective cameras preserve pose, vertical field of view and clipping range. Output aspect ratio determines the horizontal framing.
- Native instances and point instancers can share prototype geometry. The importer handles nested transforms, inactive and invisible IDs, and face-varying color. Near geometry can use one Catmull-Clark refinement step. Curve geometry uses ribbons.
- Distant geometry uses baked color. The Ptex helper selects a mip that fits each converted mesh in a 1024² atlas, with up to 8 × 8 interior texels per Ptex face. Adjacent patches of matching subdivision level share edge samples. Non-quads require subdivision for separate corner patches. Missing or unsupported texture pages fall back to surface colors.
- The island uses separate visible and lighting domes. The distant sun rectangle is approximated as a directional source. Rectangular lights and water use real-time shading. General RenderMan shader networks, displacement, volumetric water, animation and live USD edits are outside this importer.

## Test without the dataset

`ctest -R usd-island` builds a miniature stage with the island's prim layout in a temporary directory and needs only the importer packages. It has payload terrain, two ocean sheets, native palm instances with a nested, masked point instancer and B-spline curves, a rock instancer, the seven camera names, a dome and a distant sun rectangle. The test checks the navigable preview, group accounting and proxy retirement, every camera in raster and ray-traced cuts, a direct cold open, and eviction and reload under a 48 MiB scene RAM budget. Khronos validation is enabled when the layer is installed. The test is skipped without `usd-core`. It runs on software Vulkan such as lavapipe, so it verifies behavior and not performance.

To keep the stage for inspection in the viewer, run the script directly.

```sh
python3 tests/usd_island.py build/vera-stream build/vera-bench --keep build/toy-island
build/vera-viewer --scene build/toy-island/cache/island.vera --camera shotCam
```
