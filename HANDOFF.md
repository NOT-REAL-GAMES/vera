# Handoff: vision, state and next steps

Snapshot written 2026-12-17 (UTC) for the agent taking over from Claude. It covers five repositories under `NOT-REAL-GAMES`. "RB" is the project owner. Where something below was chosen by an agent and not confirmed by RB, it says so. Verify anything time-sensitive (open PRs, CI, in-flight runs) before relying on it.

## 1. Vision

There are two connected efforts.

**Vera** is an experimental C++23 rendering library for Vulkan 1.4 (C ABI, C++ wrapper, Slang shaders, SDL3 viewer, offline converters, headless benchmarks). The aspiration is a renderer that holds high frame rates with ray tracing on a wide range of hardware, from an RTX 4080 down to integrated GPUs and the Steam Deck, and that can open production-scale scenes (the Moana Island Scene, 39.9 million instance placements) by streaming them from disk.

**Engine-agnostic narrative games in glTF.** In RB's words: "the return of engine-agnostic video games in modern times". The question driving it is what holds a glTF file back from being a Telltale-style game. The answer being built is `KHR_interactivity` plus a small set of `NRG_` vendor extensions for input, dialogue and choice UI, and scenes (linked assets, shared values), an authoring tool to make such files, a self-contained runtime (nrglTF) to run them, and Vera as one engine that plays them back.

## 2. Standing rules from RB

These are decisions, not suggestions.

1. **Sparse RT is the default pipeline.** Ray grid 2x4 by default, 2x2 as the densest, 5x4 as the fallback when frames exceed the 16.67 ms budget. `--no-sparse-rt` opts out. This applies to night lighting too (`--night` is sparse by default since PR 8).
2. **Time renderer performance changes on both GPUs** of RB's workstation before calling them verified: the RTX 4080 and the Ryzen 9 7900X integrated GPU (RADV, `--gpu 1`; command shapes in `results/amd-bistro/README.md`). Reporting only 4080 numbers is not acceptable. Time before the PR merges where possible, because RB merges quickly and a regression was once found after the merge. Work aimed at alpha materials and sparse RT targets AMD integrated GPUs first.
3. **The Moana Island dataset and every cache generated from it stay on RB's machine.** Never commit them, upload them, or copy them to a cloud environment (dataset license). The repository holds only the importer, renderer, benchmark tools and instructions. Ask RB for the dataset's current local path.
4. **Vendor prefix is `NRG_` only.** `VERA_` was dropped as an extension prefix, including for renderer-specific extensions.
5. **Authoring tool first**, with Vera able to play the files back. The runtime must be a self-contained, easily available package from the start. It is named **nrglTF** and lives in its own repository.
6. **The authoring tool is a desktop application**, and should stay easy to integrate into Vera's editor later.
7. **Audio waits for proper Khronos extensions.** Do not invent an `NRG_` audio extension. Watch the Khronos audio proposals (`KHR_audio_graph` was at "Proposal" on 2026-12-16).
8. **The spec fork (`glTF`) is a documentation base to append to**, kept as a fork of KhronosGroup/glTF.
9. **Dialogue and choice UI in Vera is an interface layer in the renderer** (RB's tentative answer: "Interface layer, I guess?").
10. **Choice slots should become modular.** RB accepted four fixed `ui/showChoices` slots "for now, but aim for a more modular system later down the line".
11. **On RB's shared checkout, never switch branches or edit files in place.** Several sessions share it. Use a git worktree under `.deps/` (gitignored), for example `.deps/<topic>/`. If a `vera-viewer` is already running there it occupies the GPU and blocks timing: do not kill it, tell RB.

## 3. Repositories

All five are public. Recent pull requests are listed newest first; all are merged unless marked.

### NOT-REAL-GAMES/vera (renderer)

`main` is at `ec88f29` (merge of PR 8).

| PR | What it did |
|---|---|
| 13 | Point lights on voxel worlds (`csLightsVoxels`, `csSparseLights*Voxels`; the old call segfaulted) and on packs without compact ray hits (fragment `*Lit` shaders, full rate only). `vera_set_daylight` switches day and night at run time with the lamps kept; `vera_route_camera` returns the built-in route pose. Tests `voxel-lights` and `fragment-lights`. |
| 8 | `--night` and `--lights` use sparse RT by default in the viewer. `--no-sparse-rt` or `--rt --night` gives full rate. |
| 7 | Point lights work with sparse RT (`VERA_SPARSE_RT \| VERA_POINT_LIGHTS`, `csSparseNight*` shaders, two lamp slots per ray site, per-pixel BRDF in the resolve). Full-rate night now starts on any RT-capable GPU; it used to be allow-listed. |
| 6 | glTF import reads `MSFT_lod` and `EXT_mesh_gpu_instancing`. New `tools/gltf_stream.py` writes the streamed cache format; `vera-stream prepare x.glb` and `--scene x.glb` use it. Docs in `docs/assets.md`; test `gltf-stream`. |
| 5 | Compact draws ranked near to far; AMD integrated GPUs keep one draw list. Fixed both regressions from PR 3. |
| 4 | USD sky filtering, horizon haze, crossed-card impostor baker for instanced prototypes (8 or more transforms), `impostor` cache record. |
| 3 | Solid geometry drawn apart from cutouts; opaque cutoffs settled at pack time. Existing packs need reconverting to benefit. |
| 2 | `tests/usd_island.py` (`ctest usd-island`), an island-layout regression test that needs no dataset. |
| 1 | Sparse RT as the default pipeline (rule 1). |

Measured after PR 5: on the RTX 4080 at 3440x1440 every one of 13 views is faster than before PR 3. On the iGPU at 1280x800 the Bistro cypress raster view went from 3.4 to 9.5 FPS (visibility 291 to 85 ms) and sparse RT is back to its earlier speed; the café view is 1 to 2 percent slower in visibility.

### NOT-REAL-GAMES/nrglTF (KHR_interactivity runtime)

C++23 library with a plain C API (`include/nrgltf/nrgltf.h`), no Vulkan dependency, simdjson via FetchContent.

| PR | What it did |
|---|---|
| 6 | `NRG_interactivity_ui` (string table, locales, speakers, lines, choices, prompts through `nrgltf_ui_callbacks`) and `NRG_interactivity_scene` (linked assets and shared values through `nrgltf_scene_callbacks`; the runtime opens no files itself). |
| 5 | `nrgltf_runtime_send_event` (host to graph) and `NRG_interactivity_input`. |
| 4 | Full object model property table: materials, lights, cameras, skins, morph weights, capabilities. |
| 3 | glTF animations (start, stop, stopAt; TRS channels). |
| 2 | Runs graphs: value and flow engine, core ops, math. |
| 1 | Reads and validates the default graph. |

Conformance against KhronosGroup/glTF-Test-Assets-Interactivity at `2df474f`: 157 of 158 indexed assets and 1134 of 1135 sub-tests pass. The one failure (`pointer/CoreReadOnlyPointers_GetTests`, "/scene isValid") is a mistake in the asset that the Khronos reference engine fails too. All three NRG extension drafts run.

### NOT-REAL-GAMES/glTF-InteractivityGraph-AuthoringTool (authoring tool, fork)

React and reactflow app forked from Khronos.

| PR | What it did |
|---|---|
| 3 | Thin Electron desktop shell in `desktop/` (own `package.json`, `app://` origin, sandboxed; scripts `desktop:install`, `desktop:build`, `desktop:start`, `desktop:dist`). |
| 2 | Game Data panel in `src/nrg/` for input actions, strings and locales, speakers and linked assets. Imported when a model opens, written by both exports. |
| 1 | Authoring specs for 8 NRG ops in `src/authoring/spec/nrgNodes.ts`; `NRG_*` added to `extensionsUsed` on export. |

### NOT-REAL-GAMES/glTF (spec fork)

Draft extensions `NRG_interactivity_input`, `NRG_interactivity_ui` and `NRG_interactivity_scene` live under `extensions/2.0/Vendor/`.

| PR | What it did |
|---|---|
| 3 | Shared values are also readable and writable as pointers (`/extensions/NRG_interactivity_scene/shared/N/value`); documents defaults for omitted UI inputs. |
| 2 | `ui/showChoices` has four fixed option slots (see rule 10). |
| 1 | The three draft extensions. |

### NOT-REAL-GAMES/glTF-Community (fork)

Used only to register the vendor prefix. RB opened KhronosGroup/glTF-Community pull request 15, which adds `vendors/NRG.txt`. It was awaiting Khronos review on 2026-12-16. Once it merges, published extensions go under `extensions/NRG/NRG_name/` in that repository.

## 4. Open work and next steps

### Vera: sparse RT and night

- **Night Bistro timing is unreported.** A run on RB's workstation was capturing and timing night Bistro (sparse 2x4, 2x2, 5x4 against full-rate night, both GPUs) into `.deps/sparse-night/results/` when this was written. PRs 7 and 8 were verified only on software Vulkan (lavapipe). Check for `results.md` there before redoing the run.
- **Known weakness:** cells that list many lamps show a soft, cell-sized colour mottle, because each ray site tests two lamps per frame. Ideas not built: temporally accumulated diffuse lamp irradiance per site, more lamp slots, a lamp sample at reflection hits.
- **Steam Deck is untested** for everything. Only RB can run it. It gets the AMD integrated GPU defaults. Discrete AMD and Intel GPUs are also unmeasured.

### Vera: OpenUSD streamer and Moana Island

RB's plan has seven milestones: USD-1 direct stage opening and census; USD-2 background conversion, portable cache, navigable terrain and ocean; USD-3 hierarchical instancing, geometry streaming, complete coarse island; USD-4 Ptex streaming, subdivision, curves, environment shading; USD-5 incremental acceleration structures with matched raster and RT residency; USD-6 seven-camera benchmark, flythroughs, teleports, memory stress; USD-7 integrated GPU optimisation and Steam Deck validation.

Targets, treated as optimisation goals with 99 percent frame-budget compliance measured separately:

| Platform | Configuration | Target |
|---|---|---:|
| RTX 4080 | Native 3440x1440 raster | 240 FPS |
| RTX 4080 | Native 3440x1440, all four RT effects | 120 FPS |
| Ryzen integrated GPU | 1280x800, KRU Performance, adaptive sparse RT | 60 FPS |
| Steam Deck | 1280x800, KRU Performance, adaptive sparse RT | 60 FPS |

Where it stands:

- The full island imports and renders. First real run on the RTX 4080 (3440x1440 raster, `shotCam`): import 4 min 37 s, 5.1 GiB peak, 39,917,536 placements, 17.5 GB cache, about 415 FPS with a still camera, validation clean.
- **The main visual problem is thin palm crowns and faceted mountains.** Palms are not instanced: each has its own geometry, with fronds as curve pages of about 114k triangles and stand-ins of about 250. At `shotCam` 18,228 cells want detail and 132 get it, because the 12 million triangle detail budget goes to a few heavy `isDunesB` batches. Everything wanted totals about 30.7 billion triangles, so intermediate LOD levels are required. Some frond pages mix palms 130 m apart. `--settle-ms` stops after 8 steady frames, which is too early.
- **Planned fix, not confirmed as landed:** rank detail by benefit per triangle, add intermediate LOD levels to the cache, give each palm its own pages, fix the settle rule. This was started in a session on RB's workstation on a branch named `claude/project-thread-8cv85b`. That branch is not on the remote, so the work may exist only in a worktree or local branch on that machine, or not at all. Ask RB or look there before starting over.
- Order agreed with RB for impostors: crossed cards first (done, PR 4), then octahedral impostors for whole elements, which need hierarchical parent and child cells, with the cards kept as the RT proxy.
- Not started: sparse RT over streamed scenes, Ptex detail streaming at scale, incremental BLAS and TLAS residency, the seven-camera comparison against the PRMan references, the 60-second flight, the memory stress profiles (8 GiB RAM with 4 GiB VRAM, and 2 GiB with 1 GiB).

### Vera: glTF LOD and instancing import

PR 6 merged without RB commenting on three choices an agent made. Treat them as open to change:

1. `MSFT_screencoverage` is read as a share of view height at a 1080-pixel reference, since the extension does not define it.
2. Middle LOD levels are skipped in streamed scenes, because a streamed cell has only two states. They can be used once the island work adds intermediate levels to the cache.
3. Streamed scenes carry base colour only (a limit of the cache format); packs keep full materials.

Also, `gltf_stream.py` imports `usd_stream.py` (so it needs `usd-core`) to avoid conflicts with the island LOD work. Refactor the shared code once that work lands. No real-GPU timing was done, since the renderer did not change.

### glTF game tooling

Roadmap: 0 forks and spike (done), 1 authoring tool (mostly done), 2 runtime package (in progress), 3 live scene in Vera, 4 animation and input, 5 game extensions, 6 RT and performance.

- **In progress when this was written:** building nrglTF to WebAssembly with Emscripten, testing it under Node, then plugging it into the authoring tool as an engine so authored graphs run with the same runtime that games ship with. No PR existed yet. Check nrglTF and the tool for a new branch or PR before starting.
- **Next, and the largest piece: Vera playback (milestone 3).** Vera has no live scene. glTF is read offline by Python tools and baked to static world-space packs with one pose. There are no runtime nodes, animation, picking or object API in `vera.h`. nrglTF's object model sits behind an `ObjectModel` interface so a host can supply its own. Vera needs a live scene layer, then hosts nrglTF through its callbacks, and draws dialogue and choices in an interface layer.
- **Authoring tool leftovers:** app icon and file associations for the desktop shell; `getShared` and `setShared` nodes; config-driven choice count with generated sockets (rule 10). The last two need the tool to support several declarations per op. Known limits of the Game Data panel: removing an entry does not rewrite node references, shared values pass through uneditable, and graph-only JSON does not carry the data.
- **nrglTF leftovers:** `UserInteractions/` and `InterGlb/` test assets, Clang, MSVC and macOS builds, packaging for easy consumption (rule 5).
- **Publishing the extensions:** after the `NRG` prefix is registered, move the drafts to `extensions/NRG/` in glTF-Community.
- **Audio:** recheck the Khronos audio extension status about monthly (rule 7).

## 5. Build and test notes

### Vera

- Linux build and commands are in `README.md`. Docs worth reading first: `docs/rendering-pipeline.md`, `docs/viewer.md`, `docs/usd.md`, `docs/assets.md`, `docs/lighting.md`, `docs/benchmark.md`.
- **No GPU (CI or cloud container, Ubuntu 24.04, g++ 13):** install `mesa-vulkan-drivers libvulkan1 libglm-dev zlib1g-dev libdeflate-dev vulkan-validationlayers`. Lavapipe reports Vulkan 1.4 with ray queries. The apt Vulkan headers are 1.3, so fetch KhronosGroup Vulkan-Headers (and Vulkan-Loader if needed) v1.4.321, and a Slang release tarball from GitHub. Configure with `-DVERA_VIEWER=OFF -DSLANGC=<slangc> -DVulkan_INCLUDE_DIR=<headers>/include -DVulkan_LIBRARY=/usr/lib/x86_64-linux-gnu/libvulkan.so.1`. SDL3 is not in apt; build it from source if the viewer is needed.
- On lavapipe most tests run and a few skip (`restir-di`, `restir-gi`, `opacity-micromap-gpu`, `usd-cache`). On RB's workstation 27 of 27 ran with none skipped after PR 5. Software Vulkan is good for correctness and image diffs, never for timing.
- Importer dependencies: a virtual environment with `tools/asset-requirements.txt`, then `export VERA_USD_PYTHON=<that python>`.
- `vera-bench --image f.ppm` with fixed `--eye`, `--target` and `--time` gives byte-comparable captures. Forward with `--compact` and rays differs by one pixel between runs on `main`.
- **Timing method that worked:** build a worktree under `.deps/`, run each arm as its own process in rotated order (3 rounds for the route, 6 for Bistro), select arms with environment switches (`VERA_SOLID_DRAWS`, `VERA_ORDER_RASTER`, `VERA_NEAR_FIRST`; profile with `VERA_TRACE_PROFILE=1`), wait for a free GPU, and compare `--image` captures including old against old as a noise baseline.

### nrglTF

- GCC 13 builds. Clang could not link in the cloud container. The repository uses SHA-256 git objects.
- Conformance: configure with `-DNRGLTF_CONFORMANCE_ASSETS_DIR=<assets checkout>`. Scoring: `build/nrgltf_run_assets <assets checkout> [--verbose] [--known-failures tests/known_failures.txt]`. It fails when a listed asset starts passing, so remove names from the list as they pass.
- Sanitizers: `-DCMAKE_CXX_FLAGS="-fsanitize=address,undefined"`.
- `src/operations.inc` is generated by `tools/generate_operations.py` from the authoring tool's `generated/interactivitySchemas.ts`. `src/material_properties.inc` is generated by `tools/generate_material_properties.py`.

### Authoring tool

- Node 22. `npm ci`, then `CI=true npm test`. The dev server is `npm start`. To see the graph editor, switch the view to "Both"; the default shows only the 3D scene.
- Electron runs headless under `xvfb-run` with `--no-sandbox` and Playwright's `_electron`.

## 6. Gotchas

- **GitHub Actions were not starting on the organisation on 2026-12-17** because of an account-side problem only RB can fix. Until then a missing or failed CI result says nothing about the code. Run the tests locally and say so in the PR.
- **Night on full rate is very slow on a Steam Deck.** Use the sparse default.
- **Existing Vera packs need reconverting** to pick up the PR 3 cutoff change and the earlier hedge normal fix.
- **Moana caches re-import** if the source path changes, because the importer journal records it. Finished caches opened directly by their `.vera` path keep working.
- **Two glTF import paths in Vera.** Packs (`VERAAS01`, `assets.py convert`, `tools/asset_import.py`) have three pages per tile and no instances. Streamed caches (`VERAAS03`, the island format) have instances, one stand-in per cell and impostor cards, but base colour only.
- **nrglTF:** a default-constructed simdjson `dom::array` crashes when iterated (it asserts only in debug); copy elements into a vector. fastgltf has no hook for unknown extensions, so `extensions.KHR_interactivity` is read from the JSON directly.
- **KHR_interactivity declaration equality ignores outputs**, so an op such as `scene/getShared` can be declared for one type only per graph. That is why shared values are also exposed as pointers.
- **When a conformance test and the spec disagree, copy the reference engine** (`src/BasicBehaveEngine` in the authoring tool). Examples found: an empty-string ref literal is a null ref; a `{ref}` pointer segment stands for the ref's trailing index; `events/N` and `delays/N` pointers read as refs to themselves.
- **Authoring tool tests:** run them only through `npm test`. Running `npx jest` directly poisons the cache (clear with `npx jest --config jest.config.json --clearCache`). Jest exits non-zero only because of upstream's 70 percent coverage threshold (about 66 percent). Baseline: 331 unit tests pass, 3 skipped. `npm run test:assets` has 3 upstream failures, all "/scene isValid". Spec paths in the README are stale; specs live in `src/authoring/spec/nodes.ts`. Host-provided ops are registered by decorators and listed as `HOST_PROVIDED` in `tst/opRegistryParity.test.ts`.
- **Do not set `KHR_INTERACTIVITY_GLTF_REPO` to the spec fork.** The schema generator fetches upstream pull request refs that a fork lacks. Without the variable the committed schema is used.
- **Prefix registration goes through glTF-Community only.** Issues on KhronosGroup/glTF are no longer the route.
- **NRG and VERA are not registered prefixes yet**; `NRG` was free in both prefix lists on 2026-12-16.
