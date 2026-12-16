#include "point_lights.hpp"
#include "viewer_options.hpp"
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vera/assets.hpp>
#include <vera/vera.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;

void check(VkResult result, const char *op) {
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::string(op) + " failed with VkResult " + std::to_string(result));
}
void sdl(bool ok) {
    if (!ok)
        throw std::runtime_error(SDL_GetError());
}
using vera::viewer::controls;
using vera::viewer::Options;

const char *modeName(VkPresentModeKHR mode) {
    switch (mode) {
    case VK_PRESENT_MODE_FIFO_KHR:
        return "FIFO";
    case VK_PRESENT_MODE_MAILBOX_KHR:
        return "mailbox";
    case VK_PRESENT_MODE_IMMEDIATE_KHR:
        return "immediate";
    case VK_PRESENT_MODE_FIFO_RELAXED_KHR:
        return "FIFO-relaxed";
#ifdef VK_EXT_present_mode_fifo_latest_ready
    case VK_PRESENT_MODE_FIFO_LATEST_READY_EXT:
        return "FIFO-latest-ready";
#endif
    case VK_PRESENT_MODE_SHARED_DEMAND_REFRESH_KHR:
        return "shared-demand";
    case VK_PRESENT_MODE_SHARED_CONTINUOUS_REFRESH_KHR:
        return "shared-continuous";
    default:
        return "other";
    }
}

struct Window {
    SDL_Window *handle{};
    ~Window() {
        if (handle)
            SDL_DestroyWindow(handle);
        SDL_Quit();
    }
};

// Presentation belongs to this application. All renderer access goes through
// the public ABI, including its own Vulkan handles and completion tickets.
struct Display {
    vera::Renderer renderer;
    VeraBackend gpu;
    VkSurfaceKHR surface{};
    VkSwapchainKHR chain{};
    VkPresentModeKHR presentMode{};
    SDL_Renderer *screen{};
    SDL_Texture *upload{};
    std::vector<uint32_t> pixels;
    std::vector<VkImage> images;
    std::array<VkSemaphore, VERA_IN_FLIGHT> acquire{};
    std::vector<VkSemaphore> rendered;
    std::array<uint64_t, VERA_IN_FLIGHT> pending{};
    uint32_t slot{};
    VeraMetrics stats{};
    explicit Display(const VeraConfig &config) : renderer(config), gpu(renderer.backend()) {}
    ~Display() {
        vkDeviceWaitIdle(gpu.device);
        for (auto sem : rendered)
            vkDestroySemaphore(gpu.device, sem, nullptr);
        for (auto sem : acquire)
            vkDestroySemaphore(gpu.device, sem, nullptr);
        if (screen)
            SDL_DestroyRenderer(screen); // Also owns the upload texture.
        if (chain)
            vkDestroySwapchainKHR(gpu.device, chain, nullptr);
        if (surface)
            SDL_Vulkan_DestroySurface(gpu.instance, surface, nullptr);
    }
    const char *presentation() const { return screen ? "CPU copy" : modeName(presentMode); }
    bool init(SDL_Window *window, VkExtent2D requested, VkPresentModeKHR preferred) {
        if (!(SDL_GetWindowFlags(window) & SDL_WINDOW_VULKAN)) {
            screen = SDL_CreateRenderer(window, nullptr);
            sdl(screen != nullptr);
            if (preferred == VK_PRESENT_MODE_FIFO_KHR)
                sdl(SDL_SetRenderVSync(screen, 1));
            upload = SDL_CreateTexture(screen, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING,
                                       int(requested.width), int(requested.height));
            sdl(upload != nullptr);
            sdl(SDL_SetTextureBlendMode(upload, SDL_BLENDMODE_NONE));
            pixels.resize(size_t(requested.width) * requested.height);
            std::cout << "Vera presentation | " << SDL_GetCurrentVideoDriver() << " | CPU copy via "
                      << SDL_GetRendererName(screen) << std::endl;
            return true;
        }
        auto extent = requested;
        sdl(SDL_Vulkan_CreateSurface(window, gpu.instance, nullptr, &surface));
        VkBool32 supported{};
        check(vkGetPhysicalDeviceSurfaceSupportKHR(gpu.physical, gpu.family, surface, &supported),
              "surface support");
        if (!supported)
            throw std::runtime_error(
                "This GPU cannot present to the window. Try --gpu with another adapter.");
        VkSurfaceCapabilitiesKHR caps;
        check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu.physical, surface, &caps),
              "surface capabilities");
        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
            throw std::runtime_error("Swapchain transfer destination unsupported");
        if (caps.currentExtent.width != UINT32_MAX)
            extent = caps.currentExtent;
        else {
            extent.width = std::clamp(extent.width, caps.minImageExtent.width, caps.maxImageExtent.width);
            extent.height = std::clamp(extent.height, caps.minImageExtent.height, caps.maxImageExtent.height);
        }
        // The native size can change between the SDL query and Vulkan surface
        // creation. Do not issue a blit with the earlier, potentially larger
        // geometry. Re-query the window on the next run through the event loop.
        if (extent.width != requested.width || extent.height != requested.height)
            return false;
        uint32_t n = 0;
        check(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu.physical, surface, &n, nullptr),
              "surface format count");
        std::vector<VkSurfaceFormatKHR> formats(n);
        check(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu.physical, surface, &n, formats.data()),
              "surface formats");
        auto selected = std::find_if(formats.begin(), formats.end(), [&](const auto &fmt) {
            if ((fmt.format != VK_FORMAT_R8G8B8A8_UNORM && fmt.format != VK_FORMAT_B8G8R8A8_UNORM) ||
                fmt.colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
                return false;
            VkFormatProperties props{};
            vkGetPhysicalDeviceFormatProperties(gpu.physical, fmt.format, &props);
            return (props.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) != 0;
        });
        if (selected == formats.end())
            throw std::runtime_error("No RGBA8 or BGRA8 UNORM blit target");
        std::vector<VkPresentModeKHR> modes;
        for (;;) {
            check(vkGetPhysicalDeviceSurfacePresentModesKHR(gpu.physical, surface, &n, nullptr),
                  "present mode count");
            if (!n)
                throw std::runtime_error("Surface reports no presentation modes");
            modes.resize(n);
            auto result = vkGetPhysicalDeviceSurfacePresentModesKHR(gpu.physical, surface, &n, modes.data());
            if (result == VK_INCOMPLETE)
                continue;
            check(result, "present modes");
            modes.resize(n);
            break;
        }
        presentMode = vera::viewer::selectPresentMode(preferred, modes);
        VkSwapchainCreateInfoKHR info{};
        info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        info.surface = surface;
        info.minImageCount = vera::viewer::swapchainImageCount(presentMode, caps);
        info.imageFormat = selected->format;
        info.imageColorSpace = selected->colorSpace;
        info.imageExtent = extent;
        info.imageArrayLayers = 1;
        info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        info.preTransform = caps.currentTransform;
        info.compositeAlpha =
            VkCompositeAlphaFlagBitsKHR(caps.supportedCompositeAlpha & (0u - caps.supportedCompositeAlpha));
        info.presentMode = presentMode;
        info.clipped = VK_TRUE;
        check(vkCreateSwapchainKHR(gpu.device, &info, nullptr, &chain), "swapchain");
        check(vkGetSwapchainImagesKHR(gpu.device, chain, &n, nullptr), "swapchain image count");
        images.resize(n);
        check(vkGetSwapchainImagesKHR(gpu.device, chain, &n, images.data()), "swapchain images");
        std::cout << "Vera presentation | " << SDL_GetCurrentVideoDriver() << " | available";
        for (auto mode : modes)
            std::cout << ' ' << modeName(mode);
        std::cout << " | preferred " << modeName(preferred) << " | active " << modeName(presentMode)
                  << (presentMode != preferred ? " (fallback)" : "") << " | images " << n << std::endl;
        rendered.resize(n);
        VkSemaphoreCreateInfo sem{};
        sem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        for (auto &s : acquire)
            check(vkCreateSemaphore(gpu.device, &sem, nullptr, &s), "acquire semaphore");
        for (auto &s : rendered)
            check(vkCreateSemaphore(gpu.device, &sem, nullptr, &s), "present semaphore");
        return true;
    }
    enum class Result { Presented, Retry, Rebuild };
    Result show(VeraFrame &frame) {
        if (screen) {
            // The display GPU may be unable to import the rendering GPU's images.
            frame.capture = 1;
            auto ticket = renderer.render(frame);
            stats = renderer.wait(ticket.value);
            if (!vera_read(renderer.get(), ticket.value, pixels.data(), nullptr, pixels.size()))
                throw std::runtime_error(vera_error());
            sdl(SDL_UpdateTexture(upload, nullptr, pixels.data(), upload->w * int(sizeof(uint32_t))));
            sdl(SDL_RenderTexture(screen, upload, nullptr, nullptr));
            sdl(SDL_RenderPresent(screen));
            return Result::Presented;
        }
        if (pending[slot])
            stats = renderer.wait(pending[slot]);
        uint32_t idx = 0;
        const auto res =
            vkAcquireNextImageKHR(gpu.device, chain, 100'000'000, acquire[slot], VK_NULL_HANDLE, &idx);
        if (res == VK_ERROR_OUT_OF_DATE_KHR)
            return Result::Rebuild;
        if (res == VK_TIMEOUT || res == VK_NOT_READY)
            return Result::Retry;
        if (res != VK_SUBOPTIMAL_KHR)
            check(res, "acquire image");
        frame.destination = images[idx];
        frame.wait_binary = acquire[slot];
        // A queue completion ticket does not establish present-engine consumption.
        // Reuse this semaphore only after acquiring this particular image again.
        frame.signal_binary = rendered[idx];
        pending[slot] = renderer.render(frame).value;
        VkPresentInfoKHR present{};
        present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &rendered[idx];
        present.swapchainCount = 1;
        present.pSwapchains = &chain;
        present.pImageIndices = &idx;
        const auto r = vkQueuePresentKHR(gpu.queue, &present);
        slot = (slot + 1) % VERA_IN_FLIGHT;
        if (r == VK_ERROR_OUT_OF_DATE_KHR)
            return Result::Rebuild;
        if (r != VK_SUBOPTIMAL_KHR)
            check(r, "present image");
        return Result::Presented;
    }
};

struct Navigation {
    float yaw{}, pitch{};
    bool paused = false, frozen = false;
    bool turned = false;
    uint32_t savedEffects = 15;
    void takeControl(VeraFrame &f, bool keepPose = false) {
        if (!keepPose) {
            auto c = vera::assets::route(f.seconds);
            std::copy_n(c.eye, 3, f.eye);
            std::copy_n(c.target, 3, f.target);
        }
        const float x = f.target[0] - f.eye[0], y = f.target[1] - f.eye[1], z = f.target[2] - f.eye[2];
        yaw = std::atan2(x, -z);
        pitch = std::atan2(y, std::hypot(x, z));
        turned = false;
        f.manual_camera = 1;
        f.camera_cut = 1;
    }
    void step(VeraFrame &f, float dt) {
        if (!paused) {
            f.seconds += dt;
            if (f.work == VERA_WORLD && f.seconds >= 50) {
                f.seconds = std::fmod(f.seconds, 50.0f);
                if (!f.manual_camera)
                    f.camera_cut = 1;
            }
        }
        if (!f.manual_camera)
            return;
        const bool *key = SDL_GetKeyboardState(nullptr);
        float step = dt * (key[SDL_SCANCODE_LSHIFT] ? 24.0f : 5.0f);
        float forward = step * (key[SDL_SCANCODE_W] - key[SDL_SCANCODE_S]);
        float right = step * (key[SDL_SCANCODE_D] - key[SDL_SCANCODE_A]);
        float up = step * (key[SDL_SCANCODE_E] - key[SDL_SCANCODE_Q]);
        // Keep the exact supplied target until the user moves or looks around.
        if (!turned && !forward && !right && !up)
            return;
        turned = false;
        float look[] = {std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
        f.eye[0] += std::cos(yaw) * right;
        f.eye[1] += up;
        f.eye[2] += std::sin(yaw) * right;
        for (int i = 0; i < 3; ++i) {
            f.eye[i] += forward * look[i];
            f.target[i] = f.eye[i] + look[i];
        }
    }
    void event(SDL_Window *window, const SDL_Event &e, Options &o, Display *display) {
        auto &f = o.frame;
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_RIGHT &&
            f.work == VERA_WORLD) {
            if (!f.manual_camera)
                takeControl(f);
            SDL_SetWindowRelativeMouseMode(window, true);
        }
        if ((e.type == SDL_EVENT_MOUSE_BUTTON_UP && e.button.button == SDL_BUTTON_RIGHT) ||
            e.type == SDL_EVENT_WINDOW_FOCUS_LOST)
            SDL_SetWindowRelativeMouseMode(window, false);
        if (e.type == SDL_EVENT_MOUSE_MOTION && SDL_GetWindowRelativeMouseMode(window)) {
            yaw += .003f * e.motion.xrel;
            pitch = std::clamp(pitch - .003f * e.motion.yrel, -1.55f, 1.55f);
            turned = true;
        }
        if (e.type != SDL_EVENT_KEY_DOWN || e.key.repeat)
            return;
        auto key = e.key.scancode;
        if (key == SDL_SCANCODE_F7 && (o.config.flags & VERA_RESTIR_DI)) {
            o.reuseDirect = !o.reuseDirect;
            if (display)
                display->renderer.setRestirDI(o.reuseDirect);
            return;
        }
        if (key == SDL_SCANCODE_F6 && f.work == VERA_WORLD) {
            auto route = vera::assets::route(f.seconds);
            auto eye = f.manual_camera ? f.eye : route.eye;
            auto target = f.manual_camera ? f.target : route.target;
            std::printf("--width %u --height %u --time %.9g --rt %u --eye %.9g %.9g %.9g --target %.9g %.9g "
                        "%.9g%s%s%s%s%s%s%s%s --scale %u --temporal %u%s%s --gpu %u",
                        o.config.width, o.config.height, f.seconds, f.effects, eye[0], eye[1], eye[2],
                        target[0], target[1], target[2], o.config.flags & VERA_RESIDENT ? " --resident" : "",
                        o.config.flags & VERA_DAYLIGHT ? " --daylight" : "",
                        o.config.flags & VERA_COMPACT ? " --compact" : "",
                        o.config.flags & VERA_DEFERRED ? " --deferred" : "",
                        o.lights.empty() ? "" : " --fixed --lights ", o.lights.c_str(),
                        o.reuseDirect ? " --restir-di" : "",
                        o.config.flags & VERA_RESTIR_FAST ? " --restir-fast" : "", o.config.scale_percent,
                        o.config.temporal, o.config.jitter ? " --jitter" : "",
                        f.effects && (o.config.flags & VERA_DENOISE_RT) ? " --denoise" : "", o.config.gpu);
            if (o.config.flags & VERA_SPARSE_RT) {
                std::printf(" --sparse-rt %s", vera::sparseGrid(o.config));
                if (f.budget_ms > 0)
                    std::printf(" --budget %.9g", f.budget_ms);
                else
                    std::printf(" --fixed");
            }
            std::putchar('\n');
            std::fflush(stdout);
        }
        if (key == SDL_SCANCODE_SPACE)
            paused = !paused;
        if (key == SDL_SCANCODE_TAB) {
            SDL_SetWindowRelativeMouseMode(window, false);
            if (f.work != VERA_WORLD)
                f.work = f.work == VERA_SINGLE ? VERA_PATCHES : VERA_SINGLE;
            else if (f.manual_camera)
                f.manual_camera = 0;
            else
                takeControl(f);
            f.camera_cut = 1;
        }
        if ((o.config.flags & (VERA_POINT_LIGHTS | VERA_SPARSE_RT)) &&
            (key == SDL_SCANCODE_R || (key >= SDL_SCANCODE_1 && key <= SDL_SCANCODE_4))) {
            std::cout << "This lighting mode requires all four ray effects.\n";
            return;
        }
        if (key == SDL_SCANCODE_R && f.work == VERA_WORLD && (o.config.flags & VERA_ENABLE_RT)) {
            if (f.effects) {
                savedEffects = f.effects;
                f.effects = 0;
            } else {
                f.effects = savedEffects;
            }
            f.camera_cut = 1;
        }
        if (key >= SDL_SCANCODE_1 && key <= SDL_SCANCODE_4) {
            if (f.work != VERA_WORLD)
                f.path = uint32_t(key - SDL_SCANCODE_1);
            else if (o.config.flags & VERA_ENABLE_RT) {
                f.effects ^= 1u << (key - SDL_SCANCODE_1);
                f.camera_cut = 1;
            }
        }
        if (f.work == VERA_WORLD && key >= SDL_SCANCODE_F1 && key <= SDL_SCANCODE_F5) {
            f.seconds = 10.f * float(key - SDL_SCANCODE_F1);
            f.camera_cut = 1;
            f.manual_camera = 0;
            SDL_SetWindowRelativeMouseMode(window, false);
        }
        if (display && f.work == VERA_WORLD && !(o.config.flags & VERA_RESIDENT) &&
            (key == SDL_SCANCODE_P || key == SDL_SCANCODE_X)) {
            if (key == SDL_SCANCODE_P)
                frozen = !frozen;
            if (!vera_stream_control(display->renderer.get(), frozen, key == SDL_SCANCODE_X))
                throw std::runtime_error(vera_error());
            f.camera_cut = 1;
        }
    }
};
} // namespace

int main(int argc, char **argv) try {
    Options opts(argc, argv);
    auto lights = opts.lights.empty() ? std::vector<VeraPointLight>{} : readPointLights(opts.lights.c_str());
    Window window;
    sdl(SDL_Init(SDL_INIT_VIDEO));
    auto &cfg = opts.config;
    auto &frame = opts.frame;
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (cfg.flags & VERA_PRESENT)
        flags |= SDL_WINDOW_VULKAN;
    window.handle = SDL_CreateWindow("Vera", int(cfg.width), int(cfg.height), flags);
    sdl(window.handle != nullptr);
    if (cfg.flags & VERA_PRESENT) {
        cfg.instance_extensions = SDL_Vulkan_GetInstanceExtensions(&cfg.instance_extension_count);
        sdl(cfg.instance_extensions != nullptr);
    }
    std::cout << controls;
    std::unique_ptr<Display> display;
    Navigation nav;
    if (frame.manual_camera)
        nav.takeControl(frame, opts.initialPose);
    auto last = Clock::now(), lastTitle = last, lastSubmit = last;
    double activeSeconds = 0;
    unsigned shown = 0, sinceTitle = 0, errors = 0;
    auto release = [&] {
        if (!display)
            return;
        check(vkDeviceWaitIdle(display->gpu.device), "drain queue");
        errors += vera_validation_errors(display->renderer.get());
        display.reset();
    };
    while (!opts.limit || shown < opts.limit) {
        bool done = false;
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
                (event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_ESCAPE))
                done = true;
            else
                nav.event(window.handle, event, opts, display.get());
        }
        if (done)
            break;
        int width = 0, height = 0;
        sdl(SDL_GetWindowSizeInPixels(window.handle, &width, &height));
        if (width < 1 || height < 1 || (SDL_GetWindowFlags(window.handle) & SDL_WINDOW_MINIMIZED)) {
            SDL_Delay(16);
            last = lastTitle = lastSubmit = Clock::now();
            sinceTitle = 0;
            continue;
        }
        if (!display || cfg.width != uint32_t(width) || cfg.height != uint32_t(height)) {
            release();
            cfg.width = uint32_t(width);
            cfg.height = uint32_t(height);
            display = std::make_unique<Display>(cfg);
            if (!lights.empty())
                display->renderer.setPointLights(lights);
            if (cfg.flags & VERA_RESTIR_DI)
                display->renderer.setRestirDI(opts.reuseDirect);
            if (!display->init(window.handle, {cfg.width, cfg.height}, opts.preferredMode)) {
                release();
                SDL_Delay(10);
                continue;
            }
            if (nav.frozen && !vera_stream_control(display->renderer.get(), 1, 0))
                throw std::runtime_error(vera_error());
            last = lastTitle = lastSubmit = Clock::now();
            sinceTitle = 0;
            frame.camera_cut = 1;
        }
        auto now = Clock::now();
        nav.step(frame, std::min(.1f, std::chrono::duration<float>(now - last).count()));
        last = now;
        auto result = display->show(frame);
        if (result == Display::Result::Rebuild)
            release();
        if (result != Display::Result::Presented)
            continue;
        frame.camera_cut = 0;
        ++shown;
        ++sinceTitle;
        // Count successful presentation submissions. In mailbox mode the
        // compositor may replace queued frames before they reach the panel.
        const auto submitted = Clock::now();
        activeSeconds += std::chrono::duration<double>(submitted - lastSubmit).count();
        lastSubmit = submitted;
        double elapsed = std::chrono::duration<double>(submitted - lastTitle).count();
        if (elapsed > .4) {
            char title[256];
            const auto &m = display->stats;
            const char *mode = cfg.scene ? (frame.manual_camera ? "Fly" : "Route")
                                         : (frame.work == VERA_SINGLE ? "Single mesh" : "Patches");
            if (cfg.scene) {
                const char *technique = opts.reuseDirect                  ? "Night ReSTIR DI"
                                        : (cfg.flags & VERA_POINT_LIGHTS) ? "Night RIS"
                                        : (cfg.flags & VERA_DEFERRED)     ? "deferred"
                                        : (cfg.flags & VERA_PREPASS)      ? "prepass"
                                                                          : "forward";
                const bool sparse = cfg.flags & VERA_SPARSE_RT;
                char density[32]{};
                if (sparse && frame.budget_ms > 0)
                    std::snprintf(density, sizeof(density), "auto %.2f%%", 100 * m.rates[0]);
                const bool full = !sparse && frame.effects == 15 && m.rates[0] == 1 && m.rates[1] == 1 &&
                                  m.rates[2] == 1 && m.rates[3] == 1;
                const auto gi = full ? display->renderer.fullRateGI() : VERA_GI_NONE;
                constexpr const char *labels[] = {"",           " fragment", " shared", " independent",
                                                  " ReSTIR GI", " Fast GI"};
                std::snprintf(
                    title, sizeof(title),
                    "Vera | %s | %ux%u | %.1f FPS | %s | GPU %.2f ms | %s | visibility %.2f | shade "
                    "%.2f | glass %.2f | RT %x%s%s%s | missing %u%s",
                    mode, cfg.width, cfg.height, sinceTitle / elapsed, display->presentation(), m.gpu_ms,
                    technique, m.visibility_ms, m.lighting_ms, m.glass_ms, frame.effects,
                    sparse ? " sparse " : labels[gi],
                    sparse ? (density[0] ? density : vera::sparseGrid(cfg)) : "",
                    gi > VERA_GI_FRAGMENT && (cfg.flags & VERA_DENOISE_RT) ? " denoised" : "",
                    m.missing_pages, nav.frozen ? " | streaming paused" : "");
            } else
                std::snprintf(title, sizeof(title),
                              "Vera | %s | %ux%u | %.1f FPS | %s | GPU %.2f ms | path %u", mode, cfg.width,
                              cfg.height, sinceTitle / elapsed, display->presentation(), m.gpu_ms,
                              m.selected_path);
            SDL_SetWindowTitle(window.handle, title);
            lastTitle = submitted;
            sinceTitle = 0;
        }
    }
    release();
    std::cout << "Presented " << shown << " frames";
    if (cfg.flags & VERA_VALIDATE)
        std::cout << " with " << errors << " validation errors";
    std::cout << '\n';
    if (shown && activeSeconds > 0)
        std::printf("Average submitted to presentation %.1f FPS\n", shown / activeSeconds);
    return errors ? 1 : 0;
} catch (const std::exception &e) {
    std::cerr << "vera-viewer: " << e.what() << '\n';
    return 1;
}
