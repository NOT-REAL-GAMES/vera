#pragma once
#include "sparse_options.hpp"
#include <vera/vera.h>
#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

namespace vera::viewer {

// FIFO is mandatory for ordinary swapchains. Only an explicit immediate
// request allows tearing. Re-evaluate the preference for each new surface.
inline VkPresentModeKHR selectPresentMode(VkPresentModeKHR preferred,
                                          std::span<const VkPresentModeKHR> modes) {
    auto supports = [&](VkPresentModeKHR mode) { return std::ranges::find(modes, mode) != modes.end(); };
    if (preferred == VK_PRESENT_MODE_IMMEDIATE_KHR && supports(VK_PRESENT_MODE_IMMEDIATE_KHR))
        return VK_PRESENT_MODE_IMMEDIATE_KHR;
    if (preferred != VK_PRESENT_MODE_FIFO_KHR && supports(VK_PRESENT_MODE_MAILBOX_KHR))
        return VK_PRESENT_MODE_MAILBOX_KHR;
    if (supports(VK_PRESENT_MODE_FIFO_KHR))
        return VK_PRESENT_MODE_FIFO_KHR;
    throw std::runtime_error("Surface has no compatible presentation mode");
}

inline uint32_t swapchainImageCount(VkPresentModeKHR mode, const VkSurfaceCapabilitiesKHR &caps) {
    // Mailbox can hold a scanning image and a pending replacement. Request
    // headroom for drawing the next frame, subject to the surface limits.
    const uint32_t desired = mode == VK_PRESENT_MODE_MAILBOX_KHR ? 4u : 3u;
    const uint32_t count = std::max(caps.minImageCount, desired);
    return caps.maxImageCount ? std::min(caps.maxImageCount, count) : count;
}

template <typename T> T number(std::string_view s) {
    T value{};
    auto end = s.data() + s.size();
    auto result = std::from_chars(s.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(value))
        throw std::invalid_argument("Invalid number " + std::string(s));
    return value;
}

inline constexpr const char *controls =
    "Esc quit     Space pause time     Tab switch route / fly camera     F8 RT options menu\n"
    "Fly with right mouse, WASD, Q/E down/up and Shift to move faster.\n"
    "Gamepad: left stick move, right stick look, L2/R2 down/up, hold L3 to boost.\n"
    "View/Select toggles cursor lock. Options/Start quits.\n"
    "World: R toggles ray effects, 1 shadows, 2 reflections, 3 AO, 4 GI (--rt).\n"
    "Sparse RT and night lighting keep all four effects enabled.\n"
    "Night: sparse RT traces the light list by default. With --no-sparse-rt or --restir-di,\n"
    "F7 toggles light reuse and RT remains at full rate.\n"
    "F1-F5 jump to route segments. [ and ] cycle authored cameras. P pauses streaming. X evicts detail.\n"
    "Grid: 1 indexed, 2 mesh, 3 objects, 4 mesh objects, Tab switch grid.\n";

struct Options {
    VeraConfig config = vera_default_config();
    VeraFrame frame = vera_default_frame();
    VkPresentModeKHR preferredMode = VK_PRESENT_MODE_MAILBOX_KHR;
    uint32_t limit = 0;
    std::string lights;
    const char *sceneCache{}, *camera{};
    bool initialPose = false, reuseDirect = false, sparseDefault = false;
    bool voxels = false;
    std::optional<uint64_t> voxelSeed;
    std::string voxelScene;
    Options(int argc, const char *const *argv) {
        config.flags |= VERA_PRESENT;
        std::optional<bool> denoise;
        bool eyeSet = false, targetSet = false;
        bool scaleSet = false, night = false, widthSet = false, heightSet = false, presetSet = false,
             pathSet = false, rtSet = false, budgetSet = false, noSparse = false;
        for (int i = 1; i < argc; ++i) {
            std::string_view arg(argv[i]);
            auto value = [&]() {
                if (++i >= argc)
                    throw std::invalid_argument("Missing value after " + std::string(arg));
                return argv[i];
            };
            if (arg == "--help" || arg == "-h") {
                std::cout
                    << "vera-viewer [--scene FILE.vera|FILE.usd[a|c]|FILE.gltf|FILE.glb] [--frames N] [--validate] [--gpu N]\n"
                       "            [--camera NAME] [--scene-cache FILE.vera] [--ram-mib N] [--vram-mib N]\n"
                       "            [--width N] [--height N] [--patches] [--start seconds]\n"
                       "            [--vsync | --no-vsync | --present auto|mailbox|immediate|fifo] "
                       "[--cpu-present]\n"
                       "            [--rt [0..15]] [--budget ms] [--jitter] [--scale 25..100]\n"
                       "            [--reference-rt | --independent-ao | --restir-gi | --restir-fast]\n"
                       "            [--preset performance|balanced|quality|native|off] [--fly]\n"
                       "            [--denoise | --no-denoise]\n"
                       "            [--eye X Y Z --target X Y Z] [--resident] [--daylight] [--compact]\n"
                       "            [--sparse-rt [2x4|2x2|5x4] | --no-sparse-rt] [--night]\n"
                       "            [--lights FILE [--restir-di]]\n"
                       "            [--voxels [--voxel-seed N]]\n"
                       "            [--forward|--prepass|--deferred]   F6 prints a benchmark pose\n"
                       "Sparse RT is the default pipeline for --scene, including --night and --lights.\n"
                       "It is replaced by --rt, RT overrides, --restir-di, --denoise, --forward, --prepass, --patches, --preset off\n"
                       "or --no-sparse-rt. It uses all four effects, streaming v3 caches and pinning\n"
                       "legacy scenes, at 1280x800 with jittered KRU Performance.\n"
                       "The grid starts at one sample site per 2x4 input pixels. A 16.67 ms (60 FPS)\n"
                       "budget refines it to 2x2 with headroom and falls back to 5x4 when too slow.\n"
                       "--sparse-rt 2x2|5x4 picks the starting grid. --budget MS changes the target.\n"
                       "--budget 0 pins the starting grid.\n"
                       "--night loads night.lights beside the scene unless --lights is supplied.\n"
                       "It enables fixed --rt 15, resident deferred rendering, compact draws, ReSTIR DI\n"
                       "and Fast GI at 3440x1440 with native jitter. Bistro starts at the cafe.\n"
                       "KRU presets default to 1/3, 50%, 75%, and 100% per axis. --scale overrides.\n"
                       "Denoising runs on coherent full-rate RT frames with KRU. Default on for --night.\n"
                       "--night (or --lights FILE) lights the sparse grid from the light list. It starts at\n"
                       "1280 x 800 and adapts like daylight sparse RT. Add --no-sparse-rt or --rt for the\n"
                       "full-rate night pipeline with ReSTIR and denoising at 3440 x 1440.\n"
                       "--cpu-present copies frames through host memory for incompatible display GPUs.\n"
                       "Auto prefers mailbox, then FIFO. --vsync selects FIFO. --no-vsync tries\n"
                       "immediate (can tear), then mailbox, then FIFO. The title shows the active mode.\n"
                    << controls;
                std::exit(0);
            } else if (arg == "--scene")
                config.scene = value();
            else if (arg == "--voxels" || arg == "--voxel-world")
                voxels = true;
            else if (arg == "--voxel-seed") {
                voxelSeed = number<uint64_t>(value());
                voxels = true;
            }
            else if (arg == "--scene-cache")
                sceneCache = value();
            else if (arg == "--camera")
                camera = value();
            else if (arg == "--ram-mib" || arg == "--vram-mib") {
                const auto bytes = uint64_t(number<uint32_t>(value())) << 20;
                if (!bytes)
                    throw std::invalid_argument("Scene budgets must be positive");
                (arg == "--ram-mib" ? config.ram_bytes : config.vram_bytes) = bytes;
            } else if (arg == "--frames")
                limit = number<uint32_t>(value());
            else if (arg == "--gpu")
                config.gpu = number<uint32_t>(value());
            else if (arg == "--cpu-present")
                config.flags &= ~VERA_PRESENT;
            else if (arg == "--vsync")
                preferredMode = VK_PRESENT_MODE_FIFO_KHR;
            else if (arg == "--no-vsync")
                preferredMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
            else if (arg == "--present") {
                std::string_view mode(value());
                if (mode == "auto" || mode == "mailbox")
                    preferredMode = VK_PRESENT_MODE_MAILBOX_KHR;
                else if (mode == "fifo")
                    preferredMode = VK_PRESENT_MODE_FIFO_KHR;
                else if (mode == "immediate")
                    preferredMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
                else
                    throw std::invalid_argument("Unknown presentation mode " + std::string(mode));
            } else if (arg == "--width") {
                config.width = number<uint32_t>(value());
                widthSet = true;
            } else if (arg == "--height") {
                config.height = number<uint32_t>(value());
                heightSet = true;
            } else if (arg == "--validate")
                config.flags |= VERA_VALIDATE;
            else if (arg == "--resident")
                config.flags |= VERA_RESIDENT;
            else if (arg == "--reference-rt")
                config.flags |= VERA_REFERENCE_RT;
            else if (arg == "--independent-ao")
                config.flags |= VERA_INDEPENDENT_AO;
            else if (arg == "--restir-gi")
                config.flags |= VERA_RESTIR_GI;
            else if (arg == "--restir-fast")
                config.flags |= VERA_RESTIR_FAST;
            else if (arg == "--sparse-rt")
                parseSparseRT(config, i, argc, argv);
            else if (arg == "--no-sparse-rt")
                noSparse = true;
            else if (arg == "--night")
                night = true;
            else if (arg == "--lights") {
                lights = value();
                config.flags |= VERA_POINT_LIGHTS;
            } else if (arg == "--restir-di")
                config.flags |= VERA_RESTIR_DI;
            else if (arg == "--daylight")
                config.flags |= VERA_DAYLIGHT;
            else if (arg == "--compact")
                config.flags |= VERA_COMPACT;
            else if (arg == "--forward" || arg == "--prepass" || arg == "--deferred") {
                pathSet = true;
                config.flags &= ~(VERA_PREPASS | VERA_DEFERRED);
                if (arg == "--prepass")
                    config.flags |= VERA_PREPASS;
                if (arg == "--deferred")
                    config.flags |= VERA_DEFERRED;
            } else if (arg == "--patches")
                frame.work = VERA_PATCHES;
            else if (arg == "--fly")
                frame.manual_camera = 1;
            else if (arg == "--eye" || arg == "--target") {
                const bool eye = arg == "--eye";
                float *xyz = eye ? frame.eye : frame.target;
                for (int axis = 0; axis < 3; ++axis)
                    xyz[axis] = number<float>(value());
                (eye ? eyeSet : targetSet) = true;
            } else if (arg == "--start")
                frame.seconds = number<float>(value());
            else if (arg == "--rt") {
                rtSet = true;
                config.flags |= VERA_ENABLE_RT;
                frame.effects = (i + 1 < argc && argv[i + 1][0] != '-') ? number<uint32_t>(value()) : 15u;
            } else if (arg == "--budget") {
                budgetSet = true;
                frame.budget_ms = number<float>(value());
            } else if (arg == "--scale") {
                scaleSet = true;
                config.scale_percent = number<uint32_t>(value());
            } else if (arg == "--jitter")
                config.jitter = 1;
            else if (arg == "--denoise" || arg == "--no-denoise")
                denoise = arg == "--denoise";
            else if (arg == "--preset") {
                presetSet = true;
                std::string_view name(value());
                if (name == "off")
                    config.temporal = 0;
                else if (name == "fast" || name == "performance")
                    config.temporal = 1;
                else if (name == "balanced")
                    config.temporal = 2;
                else if (name == "quality")
                    config.temporal = 3;
                else if (name == "native")
                    config.temporal = 4;
                else
                    throw std::invalid_argument("Unknown preset " + std::string(name));
            } else
                throw std::invalid_argument("Unknown option " + std::string(arg));
        }
        if ((camera && !*camera) || (sceneCache && !*sceneCache) ||
            ((camera || sceneCache) && (!config.scene || !*config.scene)))
            throw std::invalid_argument("--camera and --scene-cache need nonempty values and --scene");
        const auto rtOverride =
            config.flags & (VERA_REFERENCE_RT | VERA_INDEPENDENT_AO | VERA_RESTIR_GI | VERA_RESTIR_FAST);
        if (noSparse && (config.flags & VERA_SPARSE_RT))
            throw std::invalid_argument("Choose either --sparse-rt or --no-sparse-rt");
        if (voxels) {
            if (config.scene)
                throw std::invalid_argument("Choose either --scene or --voxels");
            std::random_device rd;
            uint64_t seed = voxelSeed.value_or((uint64_t(rd()) << 32) ^ uint64_t(rd()));
            voxelScene = "voxels:" + std::to_string(seed);
            config.scene = voxelScene.c_str();
            if (!pathSet)
                config.flags |= VERA_DEFERRED;
            config.flags |= VERA_DAYLIGHT | VERA_RESIDENT;
        }
        // Sparse RT is the default for scenes unless another pipeline is requested.
        sparseDefault = config.scene && *config.scene && !(config.flags & VERA_SPARSE_RT) && !noSparse &&
                        !rtSet && !rtOverride && !(config.flags & VERA_RESTIR_DI) &&
                        !denoise.value_or(false) &&
                        frame.work != VERA_PATCHES && !(presetSet && !config.temporal) &&
                        !(pathSet && !(config.flags & VERA_DEFERRED));
        if (sparseDefault)
            config.flags |= VERA_SPARSE_RT;
        const bool sparse = config.flags & VERA_SPARSE_RT;
        // Adapt between the 2x2 maximum and the 5x4 fallback for 60 FPS.
        if (sparse && !budgetSet)
            frame.budget_ms = 16.67f;
        if (sparse) {
            if (rtOverride || (config.flags & VERA_RESTIR_DI) || denoise.value_or(false))
                throw std::invalid_argument(
                    "--sparse-rt cannot combine with --restir-di, RT overrides or denoising");
            if (frame.work == VERA_PATCHES || (presetSet && !config.temporal))
                throw std::invalid_argument("--sparse-rt needs a world scene and KRU");
            if (!presetSet)
                config.temporal = 1;
            presetSet = true;
        }
        // Resolve the preset after parsing so explicit settings work in either order.
        if (presetSet && !scaleSet) {
            constexpr uint32_t scale[] = {100, 33, 50, 75, 100};
            config.scale_percent = scale[config.temporal];
        }
        if (presetSet && !config.temporal && (config.scale_percent != 100 || config.jitter))
            throw std::invalid_argument("--preset off requires native resolution without jitter");
        if (!widthSet)
            config.width = night && !sparse ? 3440 : 1280;
        if (!heightSet)
            config.height = sparse ? 800 : night ? 1440 : 720;
        if (night || sparse) {
            const std::string mode = night ? "--night" : "--sparse-rt";
            // Sparse night keeps its own lamp reservoirs and the adaptive grid.
            const bool fullNight = night && !sparse;
            if (!config.scene || !*config.scene)
                throw std::invalid_argument(mode + " needs --scene");
            if (pathSet && !(config.flags & VERA_DEFERRED))
                throw std::invalid_argument(mode + " requires deferred rendering");
            if (!(config.flags & VERA_ENABLE_RT))
                frame.effects = 15;
            if (frame.effects != 15)
                throw std::invalid_argument(mode + " requires all four RT effects");
            if (fullNight && frame.budget_ms != 0)
                throw std::invalid_argument("--night requires a fixed ray budget");
            const std::filesystem::path scene(config.scene);
            config.flags &= ~VERA_PREPASS;
            config.flags |= VERA_ENABLE_RT | VERA_RESIDENT | VERA_DAYLIGHT | VERA_DEFERRED | VERA_COMPACT;
            if (night) {
                if (config.flags & (VERA_REFERENCE_RT | VERA_INDEPENDENT_AO | VERA_RESTIR_GI))
                    throw std::invalid_argument("--night uses --restir-fast and cannot combine GI modes");
                if (!(config.flags & VERA_POINT_LIGHTS))
                    lights = (scene.parent_path() / "night.lights").string();
                config.flags |= VERA_POINT_LIGHTS;
                if (fullNight)
                    config.flags |= VERA_RESTIR_DI | VERA_RESTIR_FAST;
            }
            if (!presetSet || config.temporal)
                config.jitter = 1;
            // Only the Bistro exterior has a known café pose. Other packs keep their route.
            if (!camera && !eyeSet && !targetSet && !frame.manual_camera &&
                scene.filename() == "exterior.vera" &&
                std::filesystem::absolute(scene).lexically_normal().parent_path().filename() == "bistro") {
                constexpr float eye[] = {-12.f, 3.7f, 5.f}, target[] = {-2.2f, 3.5f, -1.3f};
                std::copy_n(eye, 3, frame.eye);
                std::copy_n(target, 3, frame.target);
                eyeSet = targetSet = true;
            }
        }
        if (!config.width || config.width > 16384 || !config.height || config.height > 16384)
            throw std::invalid_argument("Dimensions must be between 1 and 16384");
        if (frame.effects > 15 || frame.seconds < 0 || frame.budget_ms < 0)
            throw std::invalid_argument("Use effect mask 0..15 and nonnegative time and budget");
        if (std::popcount(rtOverride) > 1)
            throw std::invalid_argument(
                "Choose at most one of --reference-rt, --independent-ao, --restir-gi and --restir-fast");
        if ((config.flags & VERA_POINT_LIGHTS) &&
            (lights.empty() || frame.effects != 15 || (!sparse && frame.budget_ms > 0)))
            throw std::invalid_argument(
                "--lights needs a light file and --rt 15, without --budget unless --sparse-rt is set");
        reuseDirect = config.flags & VERA_RESTIR_DI;
        initialPose = eyeSet || targetSet;
        if (initialPose) {
            if (!config.scene || !eyeSet || !targetSet || std::equal(frame.eye, frame.eye + 3, frame.target))
                throw std::invalid_argument(
                    "Manual camera requires --scene and distinct --eye X Y Z and --target X Y Z");
            frame.manual_camera = 1;
        }
        if (config.scene)
            frame.work = VERA_WORLD;
        else {
            if (config.flags & (VERA_RESIDENT | VERA_DAYLIGHT))
                throw std::invalid_argument("--resident and --daylight need --scene");
            if (rtOverride || (config.flags & VERA_ENABLE_RT) || config.temporal ||
                config.scale_percent != 100 || config.jitter || frame.manual_camera)
                throw std::invalid_argument("Ray tracing, temporal reconstruction and fly mode need --scene");
            config.flags |= VERA_ENABLE_OBJECTS;
        }
        if (config.scale_percent < 25 || config.scale_percent > 100)
            throw std::invalid_argument("Scale must be in percent, between 25 and 100");
        if (config.temporal == 4 && config.scale_percent < 100)
            throw std::invalid_argument("Native filtering needs --scale 100");
        if (!config.temporal && config.scale_percent < 100)
            config.temporal = 2;
        if (!config.temporal && config.jitter)
            config.temporal = 4;
        if (denoise.value_or(night && !sparse && config.temporal)) {
            if (!(config.flags & VERA_ENABLE_RT) || !config.temporal)
                throw std::invalid_argument("--denoise requires --rt and a KRU preset");
            config.flags |= VERA_DENOISE_RT;
        }
        frame.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
        frame.final_layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        frame.camera_cut = 1;
    }
};

} // namespace vera::viewer
