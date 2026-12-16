#include "viewer_options.hpp"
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
                              parse({"vera-viewer", "--night", "--scene", scene})}) {
        const auto &cfg = night.config;
        check(cfg.flags == full.config.flags && night.reuseDirect, "night pipeline differs from launcher");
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
              !other.config.jitter && std::filesystem::path(other.lights) == "another/night.lights",
          "night applied the Bistro camera to another pack or ignored --preset off");
    const auto scaled = parse({"vera-viewer", "--scene", scene, "--scale", "75", "--night"});
    check(scaled.config.scale_percent == 75 && scaled.config.temporal == 2 && scaled.config.jitter,
          "night forced native filtering on a scaled launch");
    for (auto [name, scale] :
         {std::pair{"quality", 75u}, {"balanced", 50u}, {"performance", 33u}, {"native", 100u}}) {
        const auto mode = parse({"viewer", "--night", "--preset", name, "--scene", scene});
        check(mode.config.scale_percent == scale && mode.config.jitter, "wrong KRU scale or sampling");
        for (auto customScale :
             {parse({"viewer", "--night", "--scene", scene, "--scale", "100", "--preset", name}),
              parse({"viewer", "--night", "--scene", scene, "--preset", name, "--scale", "100"})})
            check(customScale.config.scale_percent == 100, "KRU overrode scale");
    }
    reject({"viewer", "--night", "--scene", scene, "--preset", "off", "--scale", "50"});
    const auto day = parse({"vera-viewer", "--scene", scene, "--rt"});
    check(day.config.width == 1280 && day.config.height == 720 && !day.initialPose && day.lights.empty() &&
              !day.reuseDirect && !(day.config.flags & (VERA_POINT_LIGHTS | VERA_RESTIR_FAST)),
          "night defaults leaked into a daylight launch");
    reject({"vera-viewer", "--night"});
    reject({"vera-viewer", "--scene", scene, "--night", "--rt", "0"});
    reject({"vera-viewer", "--scene", scene, "--budget", "8", "--night"});
    reject({"vera-viewer", "--scene", scene, "--forward", "--night"});
    reject({"vera-viewer", "--scene", scene, "--night", "--restir-gi"});
    reject({"vera-viewer", "--scene", scene, "--night", "--eye", "1", "2", "3"});
}
