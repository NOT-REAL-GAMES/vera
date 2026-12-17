#include "viewer_options.hpp"
#include "island_route.hpp"
#include <algorithm>
#include <filesystem>
#include <initializer_list>
#include <stdexcept>

namespace {
using Args = std::initializer_list<const char *>;
vera::viewer::Options parse(Args args) { return {int(args.size()), args.begin()}; }

void check(bool ok, const char *reason) {
    if (!ok)
        throw std::runtime_error(reason);
}

void reject(Args args) {
    try {
        parse(args);
    } catch (const std::invalid_argument &) {
        return;
    }
    throw std::runtime_error("accepted invalid viewer settings");
}
} // namespace

int main() {
    const auto stage =
        parse({"viewer", "--camera", "rootsCam", "--scene-cache", "local cache.vera", "--ram-mib", "2048",
               "--vram-mib", "1024", "--scene", "island.usda", "--sparse-rt", "2x4"});
    check(std::string_view(stage.camera) == "rootsCam" &&
              std::string_view(stage.sceneCache) == "local cache.vera" &&
              stage.config.ram_bytes == (2ull << 30) && stage.config.vram_bytes == (1ull << 30) &&
              !stage.initialPose && stage.frame.work == VERA_WORLD && stage.frame.effects == 15,
          "authored scene and sparse options");
    reject({"viewer", "--camera", "shotCam"});
    reject({"viewer", "--scene-cache", "cache.vera"});
    reject({"viewer", "--scene", "island.usd", "--camera", ""});
    reject({"viewer", "--scene", "island.usdc", "--ram-mib", "0"});
    reject({"viewer", "--scene", "island.usda", "--vram-mib", "-1"});

    vera::island::Cameras poses{};
    for (size_t i = 0; i < poses.size(); ++i) {
        poses[i].eye[1] = poses[i].target[1] = float(i % 2);
        poses[i].target[2] = -float(i + 1);
    }
    VeraFrame sample{};
    for (unsigned i = 0; i < 601; ++i) {
        vera::island::fly(poses, sample, i, 601);
        check(sample.manual_camera && sample.eye[1] >= 0 && sample.eye[1] <= 1 && sample.target[2] == -1,
              "flight overshot or lost direction");
        if (i % 100 == 0)
            check(sample.eye[1] == poses[i / 100].eye[1], "flight missed an authored eye");
    }
    std::array<unsigned, 7> visits{};
    for (unsigned i = 0; i < 840; ++i)
        ++visits.at(vera::island::cutIndex(i, 840));
    check(std::ranges::all_of(visits, [](unsigned n) { return n == 120; }), "uneven camera cuts");
    constexpr auto scene = "bistro/exterior.vera";
    using vera::viewer::selectPresentMode;
    using vera::viewer::swapchainImageCount;
    constexpr auto immediate = VK_PRESENT_MODE_IMMEDIATE_KHR;
    constexpr auto mailbox = VK_PRESENT_MODE_MAILBOX_KHR;
    constexpr auto fifo = VK_PRESENT_MODE_FIFO_KHR;
    constexpr VkPresentModeKHR all[] = {fifo, immediate, mailbox};
    constexpr VkPresentModeKHR synced[] = {fifo, mailbox};
    constexpr VkPresentModeKHR noMailbox[] = {fifo, immediate};
    constexpr VkPresentModeKHR onlyFIFO[] = {fifo};
    auto copied = parse({"viewer", "--cpu-present", "--gpu", "1", "--scene", scene, "--sparse-rt"});
    check((parse({"viewer"}).config.flags & VERA_PRESENT) && !(copied.config.flags & VERA_PRESENT) &&
              (copied.config.flags & VERA_SPARSE_RT) && copied.config.gpu == 1 && copied.frame.effects == 15,
          "CPU presentation should only remove the Vulkan swapchain requirement");
    check(parse({"viewer"}).preferredMode == mailbox &&
              parse({"viewer", "--present", "auto"}).preferredMode == mailbox &&
              parse({"viewer", "--present", "mailbox"}).preferredMode == mailbox,
          "automatic selection should prefer mailbox");
    check(parse({"viewer", "--scene", scene, "--night", "--vsync"}).preferredMode == fifo &&
              parse({"viewer", "--present", "fifo"}).preferredMode == fifo,
          "vsync should request FIFO");
    check(parse({"viewer", "--no-vsync", "--scene", scene, "--night"}).preferredMode == immediate &&
              parse({"viewer", "--present", "immediate"}).preferredMode == immediate,
          "no-vsync should request immediate presentation");
    check(selectPresentMode(mailbox, all) == mailbox && selectPresentMode(immediate, all) == immediate &&
              selectPresentMode(fifo, all) == fifo,
          "explicit mode preference ignored");
    check(selectPresentMode(immediate, synced) == mailbox && selectPresentMode(immediate, onlyFIFO) == fifo &&
              selectPresentMode(mailbox, noMailbox) == fifo,
          "unsupported presentation mode fallback");
    VkSurfaceCapabilitiesKHR caps{};
    caps.minImageCount = 2;
    check(swapchainImageCount(mailbox, caps) == 4 && swapchainImageCount(fifo, caps) == 3 &&
              swapchainImageCount(immediate, caps) == 3,
          "wrong preferred swapchain size");
    caps.maxImageCount = 2;
    check(swapchainImageCount(mailbox, caps) == 2, "swapchain exceeds surface maximum");
    caps.minImageCount = caps.maxImageCount = 5;
    check(swapchainImageCount(immediate, caps) == 5, "swapchain below surface minimum");
    reject({"viewer", "--present"});
    reject({"viewer", "--present", "invalid"});
    const auto full =
        parse({"vera-viewer", "--scene",  scene,  "--resident",   "--daylight", "--deferred",
               "--compact",   "--width",  "3440", "--height",     "1440",       "--preset",
               "native",      "--jitter", "--rt", "15",           "--lights",   "bistro/night.lights",
               "--restir-di", "--eye",    "-12",  "3.7",          "5",          "--target",
               "-2.2",        "3.5",      "-1.3", "--restir-fast"});
    for (const auto &night : {parse({"vera-viewer", "--scene", scene, "--rt", "--night"}),
                              parse({"vera-viewer", "--night", "--scene", scene, "--no-sparse-rt"})}) {
        const auto &cfg = night.config;
        check(cfg.flags == (full.config.flags | VERA_DENOISE_RT) && night.reuseDirect,
              "night pipeline differs from launcher");
        check(cfg.width == 3440 && cfg.height == 1440 && cfg.scale_percent == 100 && cfg.temporal == 4 &&
                  cfg.jitter,
              "expected native jittered ultrawide rendering");
        check(std::filesystem::path(night.lights) == full.lights, "expected lights beside the scene");
        const auto &f = night.frame;
        check(f.work == VERA_WORLD && f.effects == 15 && f.budget_ms == 0, "expected fixed full-rate RT");
        check(night.initialPose && f.manual_camera && std::ranges::equal(f.eye, full.frame.eye) &&
                  std::ranges::equal(f.target, full.frame.target),
              "wrong Bistro camera");
    }

    const auto custom = parse({"vera-viewer", "--width",  "960",     "--lights", "other.lights",
                               "--preset",    "quality",  "--scene", scene,      "--eye",
                               "1",           "2",        "3",       "--night",  "--height",
                               "540",         "--target", "4",       "5",        "6"});
    check(custom.lights == "other.lights" && custom.config.width == 960 && custom.config.height == 540 &&
              custom.config.temporal == 3 && custom.frame.eye[0] == 1 && custom.frame.target[2] == 6,
          "night overwrote explicit options");
    const auto other =
        parse({"vera-viewer", "--scene", "another/exterior.vera", "--night", "--preset", "off"});
    check(!other.initialPose && !other.frame.manual_camera && !other.config.temporal &&
              !other.config.jitter && !(other.config.flags & VERA_DENOISE_RT) &&
              std::filesystem::path(other.lights) == "another/night.lights",
          "night applied the Bistro camera to another pack or ignored --preset off");
    const auto scaled = parse({"vera-viewer", "--scene", scene, "--scale", "75", "--night", "--no-sparse-rt"});
    check(scaled.config.scale_percent == 75 && scaled.config.temporal == 2 && scaled.config.jitter,
          "night forced native filtering on a scaled launch");
    for (auto [name, scale] :
         {std::pair{"quality", 75u}, {"balanced", 50u}, {"performance", 33u}, {"native", 100u}}) {
        const auto mode = parse({"viewer", "--night", "--preset", name, "--scene", scene, "--no-sparse-rt"});
        check(mode.config.scale_percent == scale && mode.config.jitter, "wrong KRU scale or sampling");
        check(mode.config.flags & VERA_DENOISE_RT, "expected night denoising with KRU");
        for (auto customScale :
             {parse({"viewer", "--night", "--scene", scene, "--scale", "100", "--preset", name}),
              parse({"viewer", "--night", "--scene", scene, "--preset", name, "--scale", "100"})})
            check(customScale.config.scale_percent == 100, "KRU overrode scale");
    }
    reject({"viewer", "--night", "--scene", scene, "--preset", "off", "--scale", "50"});
    for (const auto &unfiltered :
         {parse({"viewer", "--no-denoise", "--scene", scene, "--night"}),
          parse({"viewer", "--night", "--scene", scene, "--preset", "performance", "--no-denoise"}),
          parse({"viewer", "--scene", scene, "--rt", "--preset", "quality"})})
        check(!(unfiltered.config.flags & VERA_DENOISE_RT), "unexpected RT denoising");
    check(parse({"viewer", "--denoise", "--scene", scene, "--rt", "--jitter"}).config.flags & VERA_DENOISE_RT,
          "denoising ignored on implicit Native AA");
    reject({"viewer", "--scene", scene, "--night", "--preset", "off", "--denoise"});
    reject({"viewer", "--scene", scene, "--rt", "--denoise"});
    reject({"viewer", "--scene", scene, "--preset", "quality", "--denoise"});
    const auto day = parse({"vera-viewer", "--scene", scene, "--rt"});
    check(day.config.width == 1280 && day.config.height == 720 && !day.initialPose && day.lights.empty() &&
              !day.reuseDirect &&
              !(day.config.flags & (VERA_POINT_LIGHTS | VERA_RESTIR_FAST | VERA_SPARSE_RT)),
          "specialized defaults leaked into a daylight launch");
    for (const auto &sparse :
         {parse({"viewer", "--scene", scene}), parse({"viewer", "--scene", scene, "--sparse-rt"}),
          parse({"viewer", "--scene", scene, "--sparse-rt", "2x4"}),
          parse({"viewer", "--sparse-rt", "--rt", "15", "--scene", scene, "--deferred"})}) {
        const auto &cfg = sparse.config;
        check(cfg.flags == (VERA_PRESENT | VERA_SPARSE_RT | VERA_ENABLE_RT | VERA_RESIDENT | VERA_DAYLIGHT |
                            VERA_DEFERRED | VERA_COMPACT) &&
                  sparse.lights.empty() && !sparse.reuseDirect,
              "wrong sparse RT pipeline");
        check(cfg.width == 1280 && cfg.height == 800 && cfg.scale_percent == 33 && cfg.temporal == 1 &&
                  cfg.jitter,
              "expected jittered KRU Performance at 1280x800");
        const auto &f = sparse.frame;
        check(f.work == VERA_WORLD && f.effects == 15 && f.budget_ms == 16.67f && sparse.initialPose &&
                  f.manual_camera && std::ranges::equal(f.eye, full.frame.eye) &&
                  std::ranges::equal(f.target, full.frame.target),
              "wrong sparse RT mask or Bistro camera");
    }
    const auto denser = parse({"viewer", "--sparse-rt", "2x4", "--scene", scene});
    const auto baseline = parse({"viewer", "--scene", scene, "--sparse-rt"});
    check(std::string_view(vera::sparseGrid(baseline.config)) == "2x4" &&
              std::string_view(vera::sparseGrid(parse({"viewer", "--scene", scene}).config)) == "2x4",
          "sparse RT should start at 2x4");
    for (auto [name, flag] : {std::pair{"2x2", VERA_SPARSE_2X2}, {"5x4", VERA_SPARSE_5X4}}) {
        const auto grid = parse({"viewer", "--sparse-rt", name, "--scene", scene});
        check(grid.config.flags == (baseline.config.flags | flag) && grid.config.scale_percent == 33 &&
                  grid.config.temporal == 1 && grid.frame.effects == 15 &&
                  grid.frame.budget_ms == baseline.frame.budget_ms &&
                  std::string_view(vera::sparseGrid(grid.config)) == name,
              "the grid option should only change the starting sparse grid");
    }
    const auto pinned = parse({"viewer", "--scene", scene, "--budget", "0"});
    check((pinned.config.flags & VERA_SPARSE_RT) && pinned.frame.budget_ms == 0, "--budget 0 should pin the grid");
    check(parse({"viewer", "--budget", "8", "--scene", scene}).frame.budget_ms == 8, "custom sparse budget");
    for (const auto &raster : {parse({"viewer", "--scene", scene, "--no-sparse-rt"}),
                               parse({"viewer", "--scene", scene, "--forward"}),
                               parse({"viewer", "--scene", scene, "--preset", "off"}),
                               parse({"viewer", "--scene", scene, "--rt", "7"})})
        check(!(raster.config.flags & VERA_SPARSE_RT) && raster.frame.budget_ms == 0 &&
                  raster.config.height == 720,
              "an explicit pipeline should replace the sparse default");
    check(!(parse({"viewer"}).config.flags & VERA_SPARSE_RT), "sparse RT needs a scene");
    reject({"viewer", "--scene", scene, "--sparse-rt", "--no-sparse-rt"});
    const auto sparseCustom =
        parse({"viewer", "--gpu", "1", "--height", "900", "--preset", "quality", "--scene", "other.vera",
               "--sparse-rt", "--width", "1440", "--scale", "60", "--no-denoise"});
    check(sparseCustom.config.gpu == 1 && sparseCustom.config.height == 900 &&
              sparseCustom.config.width == 1440 && sparseCustom.config.temporal == 3 &&
              sparseCustom.config.scale_percent == 60 && sparseCustom.config.jitter &&
              !sparseCustom.initialPose,
          "sparse RT overwrote explicit options or applied the Bistro pose to another scene");
    reject({"viewer", "--sparse-rt"});
    reject({"viewer", "--scene", scene, "--sparse-rt", "2x4", "--sparse-rt", "5x4"});
    reject({"viewer", "--scene", scene, "--sparse-rt", "0x4"});
    // Night on the sparse grid: the light list without the full-rate reservoirs,
    // the denoiser or the ultrawide default, and with the adaptive budget.
    for (const auto &dusk : {parse({"viewer", "--scene", scene, "--sparse-rt", "2x4", "--night"}),
                             parse({"viewer", "--night", "--scene", scene, "--sparse-rt"}),
                             parse({"viewer", "--night", "--scene", scene})}) {
        const auto &cfg = dusk.config;
        check(cfg.flags == (baseline.config.flags | VERA_POINT_LIGHTS) && !dusk.reuseDirect &&
                  cfg.width == 1280 && cfg.height == 800 && cfg.temporal == 1 && cfg.jitter,
              "wrong sparse night pipeline");
        check(std::filesystem::path(dusk.lights) == std::filesystem::path(scene).parent_path() / "night.lights",
              "sparse night should load the lights beside the scene");
        check(dusk.frame.effects == 15 && dusk.frame.budget_ms == 16.67f && dusk.initialPose,
              "wrong sparse night mask, budget or Bistro camera");
    }
    const auto rig = parse({"viewer", "--scene", scene, "--sparse-rt", "5x4", "--lights", "other.lights",
                            "--budget", "0"});
    check((rig.config.flags & VERA_POINT_LIGHTS) && (rig.config.flags & VERA_SPARSE_5X4) &&
              rig.lights == "other.lights" && rig.frame.budget_ms == 0 && !rig.reuseDirect,
          "an explicit light list should work with sparse RT");
    reject({"viewer", "--scene", scene, "--sparse-rt", "--night", "--denoise"});
    reject({"viewer", "--scene", scene, "--sparse-rt", "--night", "--restir-fast"});
    reject({"viewer", "--sparse-rt", "--scene", scene, "--rt", "0"});
    reject({"viewer", "--scene", scene, "--rt", "7", "--sparse-rt"});
    auto adaptive =
        parse({"viewer", "--scene", scene, "--preset", "native", "--budget", "16.67", "--sparse-rt", "2x4"});
    check(adaptive.frame.budget_ms == 16.67f && adaptive.frame.effects == 15 &&
              adaptive.config.flags == denser.config.flags && adaptive.config.temporal == 4 &&
              adaptive.config.scale_percent == 100 && adaptive.config.jitter,
          "adaptive sparse grid changed native AA or the ray mask");
    reject({"viewer", "--scene", scene, "--sparse-rt", "--budget", "-1"});
    reject({"viewer", "--scene", scene, "--sparse-rt", "--preset", "off"});
    for (auto option : {"--denoise", "--restir-di", "--reference-rt", "--independent-ao",
                        "--restir-gi", "--restir-fast", "--forward", "--prepass", "--patches"})
        reject({"viewer", "--scene", scene, option, "--sparse-rt"});
    reject({"vera-viewer", "--night"});
    reject({"vera-viewer", "--scene", scene, "--night", "--rt", "0"});
    // Night is sparse by default, so a budget is valid until full rate is requested.
    check(parse({"vera-viewer", "--scene", scene, "--budget", "8", "--night"}).frame.budget_ms == 8,
          "sparse night should accept a budget");
    check((parse({"viewer", "--scene", scene, "--lights", "other.lights"}).config.flags &
           (VERA_SPARSE_RT | VERA_POINT_LIGHTS)) == (VERA_SPARSE_RT | VERA_POINT_LIGHTS),
          "a light list should use the sparse default");
    reject({"vera-viewer", "--scene", scene, "--budget", "8", "--night", "--no-sparse-rt"});
    reject({"vera-viewer", "--scene", scene, "--forward", "--night"});
    reject({"vera-viewer", "--scene", scene, "--night", "--restir-gi"});
    reject({"vera-viewer", "--scene", scene, "--night", "--eye", "1", "2", "3"});
}
