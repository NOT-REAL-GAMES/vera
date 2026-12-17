# Amazon Lumberyard Bistro in Vera

Vera renders the exterior from [Amazon Lumberyard Bistro, ORCA](https://developer.nvidia.com/orca/amazon-lumberyard-bistro) (Amazon Lumberyard, July 2017). The scene is licensed under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Keep this attribution and the conversion notes with captures and converted assets.

## Fly around

Run these commands individually from the checkout after building Vera and preparing the pack. The default camera faces the corner café and scooter.

```sh
tools/bistro_view.sh
tools/bistro_view.sh rt street
tools/bistro_view.sh raster canopy
```

The first argument selects `adaptive`, `rt` (full rate), or `raster`. The second selects `corner`, `street` or `canopy`. Append viewer options such as `--width 1720 --height 720` after both arguments to fit a smaller window. The default is 3440 × 1440 with native temporal filtering and jitter.

In either RT mode, **R** switches all current ray effects off and back on at the same camera. **1–4** toggle shadows, reflections, ambient occlusion and diffuse GI respectively. These switches retain the acceleration structures. Launch the raster mode for a run without any RT allocation. Hold the right mouse button to look, use WASD to move, Q/E to descend or ascend, and F6 to print a camera pose. Tab and F1–F5 use the synthetic benchmark route, which is unrelated to Bistro.

## Night lighting

From `build/`, open the café with the optimized night preset.

```sh
./vera-viewer --scene bistro/exterior.vera --rt --night
```

The viewer loads `bistro/night.lights` and enables ReSTIR DI and Fast ReSTIR GI at native 3440 × 1440 with jitter. The preset implies `--rt 15`, so you can omit `--rt`. Press **F7** to toggle direct-light reuse. CMake copies the recorded light list into a fresh viewer build and preserves an existing rig. Use `--lights FILE` to select a different list.

The launcher also supports other cameras and lighting comparisons. Run these from the repository root.

```sh
tools/bistro_view.sh night-di corner
tools/bistro_view.sh night-di corner --restir-fast
tools/bistro_view.sh night-di street
tools/bistro_view.sh night canopy
```

The `--rt` in that command selects full rate. Without it, `--night` alone runs [sparse night](viewer.md#sparse-night), the default and the right choice on integrated or handheld GPUs. It traces the light list on the sparse grid at 1280 × 800 instead of five to six rays per pixel.

The Linux RTX 4080 profile enables meshlet-ordered cutout hits automatically on compatible scenes. Vera compacts the KHR BLAS by default on this path. Startup still needs enough memory for the original build. Set `VERA_COMPACT_NIGHT_BLAS=0` to disable compaction. See the [café image and measurements](../results/night/meshlet/README.md).

The launcher can generate the 427 lights from `build/bistro/exterior.npz` with NumPy. To use the recorded rig with an existing pack, set `BISTRO_LIGHTS=results/night/bistro.lights`. Press **F7** in `night-di` to switch estimators live. Both modes keep all four effects at full rate, so the daytime **R** and **1–4** controls are disabled. The `night` mode saves the DI buffer allocation. Append `--restir-fast` to either night mode for optional GI reuse. The [paired comparison](../results/night/README.md) uses shared AO and GI in both modes.

The first two launcher commands keep ReSTIR DI enabled and vary GI reuse at launch. Both include a shadowed local light sample at each eligible diffuse hit. See the [Fast GI night comparison](../results/night/bounce/README.md) for four native views, frame times and slow-motion crops. F7 changes only the direct-light estimator.

## Convert the original scene

Download Bistro v5.2 from the [ORCA source page](https://developer.nvidia.com/orca/amazon-lumberyard-bistro), save it as `.deps/bistro/Bistro_v5_2.zip` and verify its SHA-256 against [the input digest](../results/bistro/source-sha256.txt). The following steps assume Linux and a C/C++ compiler. The converter uses the optional [ufbx](https://github.com/ufbx/ufbx/tree/v0.20.0) source. No FBX library is linked into the renderer.

```sh
mkdir -p .deps/ufbx build/bistro
sha256sum -c results/bistro/source-sha256.txt
python3 -m zipfile -e .deps/bistro/Bistro_v5_2.zip .deps/bistro
for ext in c h; do
    curl -fSL "https://raw.githubusercontent.com/ufbx/ufbx/v0.20.0/ufbx.$ext" -o ".deps/ufbx/ufbx.$ext"
done
python3 -m venv .deps/assets-venv
py=.deps/assets-venv/bin/python
"$py" -m pip install 'numpy>=1.26' 'Pillow>=10'
root=.deps/bistro/Bistro_v5_2
"$py" tools/bistro_geometry.py "$root/BistroExterior.fbx" build/bistro/exterior.npz
"$py" tools/bistro_pack.py "$root" build/bistro/exterior.npz build/bistro/exterior.vera
```

The converter flattens the static mesh instances, converts the scene to metres with Y up, flips texture V, welds identical vertices and spatially sorts the triangles within each page. It preserves 2,832,120 triangles, including 18 degenerate input triangles, and 132 material assignments. Each of the three texture levels includes the complete geometry. The default cap on the longest edge of a texture is 1024 texels. Use `--max-size 512` for a smaller pack. Coarse texture levels can change alpha coverage.

The packer rebuilds normals on the Bistro hedge cards that carried a constant upward normal. This removes the [eye-height seam across from the café](../results/night/hedge/README.md). For an older pack, rerun the last command above using the existing NPZ and reopen the scene.

Base maps hold sRGB color and linear coverage. The paired linear texture contains DirectX normal XY, roughness and metalness. Twelve materials use a 0.5 alpha cutoff. The other 120 skip coverage reads. The loader uses a dielectric fallback on the transparent label with no specular map. The two textured emissive signs use mean linear emission. Transmission is not inferred from material names. Vera uses its own sun, sky and scene probes in place of the Falcor environment setup and analytic light rig. These are Vera renditions of the scene. The interior variants are outside this comparison.

## Reproduce the measurements

```sh
tools/bistro_bench.sh                      # all twelve runs
tools/bistro_bench.sh corner travel        # just these two cameras
bash results/bistro/film.sh                # separate untimed video capture
```

The benchmark script needs FFmpeg for lossless screenshots. It writes CSV files, console logs and native PNGs to `build/bistro/results` by default. Set `BISTRO_RESULTS` to change this directory. Each mode creates a fresh renderer. Every run enables the deferred visibility buffer, compacted indirect commands, daylight, native filtering, subpixel jitter and all six full-detail pages.

The `street` view starts at the FBX camera using Vera's 68° vertical field of view. The `travel` run starts there and moves 13.28 m toward the bakery over the measured frames. Use `--dolly DX DY DZ` in vera-bench with an explicit eye and target to translate both by a total vector. The warmup stays at the starting pose. A common `--step` keeps the simulated time identical across modes. The last frame pose is held for an untimed screenshot. Viewer presentation can be refresh-limited.

Compare the [original captures](../results/bistro/README.md) with the [updated lighting, speed and frame deadlines](../results/radiance/README.md). The sparse daylight pass is enabled automatically by the viewer and benchmark presets. The full-rate preset keeps all four ray sample rates at 100%.

## Compare full-rate ray schedulers

Use the fixed full-rate preset to compare the same camera. The override switches are mutually exclusive.

```sh
tools/bistro_view.sh rt corner
tools/bistro_view.sh rt corner --restir-fast
tools/bistro_view.sh rt corner --restir-gi
tools/bistro_view.sh rt corner --independent-ao
tools/bistro_view.sh rt corner --reference-rt
```

The eligible NVIDIA compute path shares a single diffuse ray with ambient occlusion. ReSTIR GI adds previous-frame sample reuse to that path. Fast mode stores one sample per 2 × 2 block, while the full version stores one per input pixel. The independent option restores a separate short AO query. The last command selects the earlier fragment path. The viewer title identifies full-rate lighting and the benchmark prints the configured path as `full_rate_gi`. Only frames with all four rates at 100% use the compute shader. Adaptive reductions, partial masks and unsupported scenes keep the general shader.

The [Fast ReSTIR visibility report](../results/visibility/README.md) compares the previous and optimized kernels, including a slowed video of the awning, a replay of skipped rays, and the option to check every path. Use `bash results/restir/fast.sh` to compare shared, full and fast runs with the current build. The [original three-way measurements](../results/restir/fast/README.md) predate the visibility changes.

Run `bash results/restir/bench.sh` for the [shared and ReSTIR comparison](../results/restir/README.md) under `build/restir/results`. The script checks the extra reservoir allocation to detect fallback. Run `bash results/coherence/bench.sh` followed by `python3 results/coherence/compare.py build/coherence/results` for the [earlier fragment and independent AO comparison](../results/coherence/README.md). Both audits count frames within 5 ms.
