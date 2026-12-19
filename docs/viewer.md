# Interactive viewer

Build the viewer with SDL3 and the sample route. Run from the repository root.

```sh
cmake --build build --target vera-viewer vera_route
build/vera-viewer --scene build/route.vera
build/vera-viewer --scene build/route.vera --eye 0 2 6 --target 0 2 -1 --daylight --resident
build/vera-viewer --scene build/route.vera --rt 15 --budget 8.333 --scale 50 --preset balanced --jitter
build/vera-viewer --patches
```

By default the window is 1280 × 720. Use `--gpu N` to select an adapter, `--width N --height N` to choose the initial window size, `--start 12` to begin at 12 seconds and `--fly` to start from the current route position in manual mode. `--frames 8 --validate` runs a short presentation test on systems with the Khronos validation layer. Use the offscreen benchmark for uncapped performance results.

Use `--eye X Y Z --target X Y Z` together to start in fly mode at a benchmark pose. Both positions use world coordinates with Y up. The target is a point distinct from the eye. The scene clock keeps running until you press Space. For imported scenes, `--daylight` omits the sample route's procedural lamps and selects the outdoor sun, sky and exposure. Use `--compact` for compacted indirect cluster draws on compatible hardware. Use `--resident` to load the full detail level at startup and hold it in memory. This mode requires enough RAM and VRAM for the scene and disables the P and X streaming controls.

For [Bistro at night](bistro.md#night-lighting), run `./vera-viewer --scene bistro/exterior.vera --rt --night` from `build/`. The viewer reads `night.lights` beside the scene unless you pass `--lights FILE`. The preset enables resident deferred rendering, compact indirect draws, all four ray effects at full rate, ReSTIR DI and Fast ReSTIR GI. Bistro opens at the café at 3440 × 1440 with native temporal filtering and jitter. Explicit dimensions, preset and camera settings take precedence. The [Linux RTX 4080 profile](experiments.md) also enables automatic BLAS compaction on eligible scenes.

For manual configuration, use `--lights FILE --resident --deferred --rt 15` and optionally add `--restir-di` or `--restir-fast`. Point lights require a fixed full ray budget or sparse RT. In `vera-bench`, `--sunlit` keeps the sun and sky with the lamps and `--moonlit` forces night; `--voxels --lights FILE` lights a voxel world. **R** and **1–4** remain disabled while point lights are active. See [nighttime captures and timings](../results/night/README.md).

## Sparse RT

Sparse RT is the viewer's default pipeline whenever you pass `--scene`. From `build/`, run `./vera-viewer --gpu 1 --scene bistro/exterior.vera`. Use the index of your rendering GPU. The [Raphael benchmark](../results/amd-bistro/README.md) uses jittered KRU Performance with a 427 × 267 input and a 1280 × 800 output. The viewer allows other dimensions and active KRU presets.

On the Steam Deck, try these launch options with `build/` as the working directory.

```sh
./vera-viewer --scene bistro/exterior.vera
```

The grid specifies how many **input** pixels share one sample site. The viewer starts at one site per 2×4 block and gives the GPU 16.67 ms per frame (60 FPS). With headroom it refines to 2×2, the densest grid. When frames get too slow it falls back to 5×4. At the default resolution the 2×2, 2×4 and 5×4 grids schedule 28,676, 14,338 and 5,762 sites per frame. KRU and the output resolution stay the same. The title shows `RT f sparse auto` and the percentage of input pixels scheduled for ray sampling. Press **F6** to print a matching benchmark command line, including the grid and camera pose.

`--sparse-rt 2x2` or `--sparse-rt 5x4` picks the starting grid. `--budget MS` changes the frame target, for example to keep native resolution through expensive views.

```sh
./vera-viewer --scene bistro/exterior.vera --preset native --budget 16.67
```

`--budget 0` pins the starting grid. The title then shows `RT f sparse 2x4`. All four effects stay on. Reflections and thin shadows can soften on the 5×4 fallback. If the GPU is still over budget there, frame rate will fall. Use the [café alley replay](../results/amd-bistro/README.md#native-cafe-alley) to compare fixed and adaptive grids.

`--rt`, `--restir-di`, the RT overrides, `--denoise`, `--forward`, `--prepass`, `--preset off` and `--no-sparse-rt` select another pipeline instead.

Both sparse modes automatically [fill gaps in lighting](rendering-pipeline.md#sparse-daylight-rt) using the visible surface, nearby rays and the daylight shadow map. Leave off `--denoise` with sparse RT. That switch selects the separate full-rate ray filter.

On AMD integrated GPUs the default build automatically combines [alpha tiles and meshlet-ordered ray hits](../results/amd-bistro/README.md#alpha-tiles-and-meshlet-hits) with `--sparse-rt` on compatible scenes. Both fixed and adaptive grids use it. Existing Bistro packs work without conversion. Set `VERA_TRACE_PROFILE=1` before the command to check for `alpha_tiles=1 meshlet_hits=1` at startup. See the [independent switches](experiments.md#sparse-visibility-on-amd-integrated-gpus) for comparisons.

Sparse RT requires a resident deferred scene compatible with compact hit records. It cannot be combined with `--restir-di`, RT overrides or the separate ray denoiser.

### Sparse night

`--night` (or `--lights FILE`) lights the sparse grid from the light list by default, like daylight:

```sh
./vera-viewer --gpu 1 --scene bistro/exterior.vera --night
```

This suits GPUs that cannot afford five to six rays per pixel, such as integrated and handheld AMD devices. It starts at 1280 × 800 with the performance preset and adapts the grid to the frame budget like daylight sparse RT. Each ray site keeps two shadow-tested lamps and the final pass shades every pixel with the lamps of its four nearest sites. It does not use ReSTIR DI, Fast GI or the ray denoiser, so **F7** is inactive and lamp shadows are softer than at full rate. Add `--no-sparse-rt` or `--rt` (as in `--rt --night`) for the [full-rate night pipeline](bistro.md#night-lighting) at 3440 × 1440, which now starts on any GPU with ray queries.

## Presentation and V-Sync

If the desktop cannot import images from the rendering GPU, append `--cpu-present`. Vera still renders on the selected GPU. The viewer waits for each frame, copies the final color through host memory and uploads it to SDL for display. The title shows **CPU copy**. This adds latency and bandwidth cost. Use `--vsync` to request SDL synchronization. Vulkan swapchain modes apply only to the default presentation path.

From `build/`, try `./vera-viewer --scene bistro/exterior.vera --rt --night --preset balanced --no-vsync`. The viewer lists the available modes for the current SDL window, reports any fallback and shows the active Vulkan presentation mode next to the FPS counter. It checks support again when rebuilding the swapchain.

| Option | Preference, in order | Behavior |
| --- | --- | --- |
| Default, `--present auto` or `--present mailbox` | Mailbox, FIFO | Mailbox can replace a pending frame with a newer one and display at refresh without tearing. |
| `--no-vsync` or `--present immediate` | Immediate, mailbox, FIFO | Immediate requests presentation without waiting for vertical blank and can tear. |
| `--vsync` or `--present fifo` | FIFO | Queues frames in order at display refresh. This was the previous viewer default. |

The title shows the rate of successful presentation submissions. The closing log averages that rate over active rendering time, including initial frames. Some submitted frames may be replaced before scanout. A compositor or driver can still limit presentation, especially in a window. A 240 Hz display refreshes once every 4.17 ms, so FIFO can hold the viewer near 240 FPS even when GPU work takes only 1.35 ms. Use `vera-bench` to isolate renderer throughput from presentation.

## Comparing KRU presets

From `build/`, run one command at a time. The first four use the same nighttime café pose, 3440 × 1440 output, jitter and full RT at the chosen input resolution. The final command bypasses KRU for an unfiltered native reference.

```sh
./vera-viewer --scene bistro/exterior.vera --rt --night --preset native
./vera-viewer --scene bistro/exterior.vera --rt --night --preset quality
./vera-viewer --scene bistro/exterior.vera --rt --night --preset balanced
./vera-viewer --scene bistro/exterior.vera --rt --night --preset performance
./vera-viewer --scene bistro/exterior.vera --rt --night --preset off
```

Night mode enables [ray denoising](reconstruction.md#ray-denoising) with each KRU preset. Append `--no-denoise` to compare the same camera and preset with the filter disabled. The title shows `denoised` while the pass is active. The [motion and noise study](../results/night/kru-rays/README.md) compares Native AA, Quality and Performance with full RT. Use `--denoise` to request filtering explicitly on compatible daylight scenes with RT and KRU.

Native AA uses full resolution. Quality, Balanced and Performance use 75%, 50% and one third per axis. `fast` is an alias for Performance. An explicit `--scale` overrides the preset scale. Native AA and Off require 100%, and Off rejects `--jitter`. Outside `--night`, add `--jitter` for subpixel sampling or omit it for fixed sampling. For the same café in daylight, run the following from `build/`.

```sh
./vera-viewer --scene bistro/exterior.vera --rt --daylight --resident --deferred --compact \
  --width 3440 --height 1440 --eye -12 3.7 5 --target -2.2 3.5 -1.3 --preset quality --jitter
```

To inspect the [Balanced and Performance motion update](../results/night/kru-motion/README.md), strafe past the café with **A** and **D** and watch the window frames and light strings. The [original night comparison](../results/night/kru/README.md) covers all four presets. The [hedge correction](../results/night/hedge/README.md) is baked into the exterior pack. Use the updated pack when comparing foliage. See [KRU reconstruction](reconstruction.md) for exact scales, pass budgets and replay commands.

## Controls

Steam Deck and other SDL3 gamepads work automatically. If the sticks act like a mouse or keyboard in Desktop Mode, launch the viewer through Steam with a **Gamepad** layout. The viewer accepts gamepad input while its window has focus.

| Steam Deck | Action |
| --- | --- |
| Left stick | Fly forward, backward or strafe |
| Right stick | Look around |
| L2 / R2 | Descend / ascend |
| Hold L3 (click the left stick) | Move faster |
| View (Select/Back, left of the screen) | Toggle cursor lock in a world |
| Options ☰ (Start) | Quit the viewer |

Moving either stick or squeezing a trigger switches from the automatic route to fly mode at the current camera position. Press **Tab** to return to the route.

Press **View** once to hide and lock the cursor for mouse or trackpad look without holding the right mouse button. Press it again to free the cursor. The sticks work either way. Switching back to the route, losing window focus or disconnecting the controller clears the toggle.

| Control | Action |
| --- | --- |
| Escape | Quit |
| R | Disable and restore the selected ray effects when started with `--rt` |
| Space | Pause the route and scene clock |
| Tab | Switch between the route and manual camera in a world, or one grid mesh and 1,000 patches |
| Right mouse drag | Enter manual mode and look around |
| W, A, S, D | Fly forward, strafe left, move backward and strafe right |
| Q, E, Left Shift | Move down, move up, speed up |
| F1 through F5 | Jump to a route segment and reset history |
| F6 | Print camera coordinates and timing arguments for a matching bench run |
| F7 | Toggle direct-light reuse with `--night` or `--restir-di` |
| P, X | Pause or resume detail streaming, evict fine detail |
| 1 through 4 in a world | Toggle shadows, reflections, ambient occlusion or global illumination when ray tracing is enabled |
| 1 through 4 on the grid | Select indexed draws, mesh shaders, shader objects with indexed draws, or shader objects with mesh shaders |

Pass `--rt 0` to initialize ray queries with all four effects off. A mask from 1 to 15 enables the corresponding bits. The `--night` preset implies `--rt 15`. Otherwise omitting `--rt` avoids ray tracing setup. In world mode the title shows the ray mask in hexadecimal, the last measured GPU time and the number of missing pages. [Reconstruction options](reconstruction.md) apply to world mode.

For [Bistro](bistro.md#compare-full-rate-ray-schedulers), run `tools/bistro_view.sh rt corner` to use the shared AO and GI ray on eligible hardware. Append `--restir-fast` for one reservoir per 2 × 2 block, `--restir-gi` for one per pixel or `--independent-ao` for a separate occlusion ray. When all four effects are at full rate, the title shows the configured path after the mask. If ReSTIR cannot fit, look for `shared` or `fragment` there.

The application owns its window, surface and swapchain. It obtains the Vulkan device from Vera, asks Vera to blit into the acquired image and presents after the per-image semaphore signals. A separate acquisition semaphore belongs to each frame slot. Resizing rebuilds the renderer and its history, so a resize can briefly interrupt drawing.

### Profiling a slow view

The default scene path tests depth and alpha coverage before lighting. Use `--forward` to compare the original single pass or `--deferred` to shade from triangle IDs. The title displays the most recent whole GPU frame time including output to the swapchain. Visibility, shading and glass costs use consecutive GPU timestamps in milliseconds. The forward path combines visibility and shading. The split times omit setup, ray builds, optional reconstruction and delivery. Presentation pacing affects FPS.

Press F6 in fly mode. Append the printed arguments to `build/vera-bench --scene build/route.vera --fixed`. Use the same pack, size and mode. Match the [scale, temporal mode and jitter](reconstruction.md) separately, for example `--scale 75 --temporal 3 --jitter` for nighttime Quality. The replay holds the pose and scene time fixed. The sequence of stochastic samples starts from the benchmark warmup. Offscreen measurements exclude the window system. Run `python3 tools/foliage.py` to compare overlapping leaf cards against a street view with each rendering path and mask 0 or 15.
