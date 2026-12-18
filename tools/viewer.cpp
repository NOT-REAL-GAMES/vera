#include "point_lights.hpp"
#include "viewer_imgui.hpp"
#include "viewer_input.hpp"
#include "viewer_options.hpp"
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vera/assets.hpp>
#include <vera/vera.hpp>

#include <algorithm>
#include <array>
#include <chrono>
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
    std::vector<VkImageView> imageViews;
    VkExtent2D swapchainExtent{};
    std::array<VkSemaphore, VERA_IN_FLIGHT> acquire{};
    std::vector<VkSemaphore> rendered;
    std::array<uint64_t, VERA_IN_FLIGHT> pending{};
    uint32_t slot{};
    VeraMetrics stats{};
    bool streamed{};
    vera::viewer::ImGuiOverlay overlay;
    explicit Display(const Options &opts)
        : renderer(opts.config, opts.sceneCache, opts.camera), gpu(renderer.backend()) {
        VeraSceneStatus status{};
        streamed = opts.config.scene && vera_scene_status(renderer.get(), &status);
    }
    ~Display() {
        vkDeviceWaitIdle(gpu.device);
        overlay.shutdown();
        for (auto view : imageViews)
            vkDestroyImageView(gpu.device, view, nullptr);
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
        const bool canOverlay = (caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0;
        info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                          (canOverlay ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0u);
        info.preTransform = caps.currentTransform;
        info.compositeAlpha =
            VkCompositeAlphaFlagBitsKHR(caps.supportedCompositeAlpha & (0u - caps.supportedCompositeAlpha));
        info.presentMode = presentMode;
        info.clipped = VK_TRUE;
        check(vkCreateSwapchainKHR(gpu.device, &info, nullptr, &chain), "swapchain");
        check(vkGetSwapchainImagesKHR(gpu.device, chain, &n, nullptr), "swapchain image count");
        images.resize(n);
        check(vkGetSwapchainImagesKHR(gpu.device, chain, &n, images.data()), "swapchain images");
        swapchainExtent = extent;
        if (canOverlay) {
            imageViews.resize(n);
            for (uint32_t i = 0; i < n; ++i) {
                VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
                vi.image = images[i];
                vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
                vi.format = selected->format;
                vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                check(vkCreateImageView(gpu.device, &vi, nullptr, &imageViews[i]), "swapchain image view");
            }
            overlay.init(window, gpu, selected->format, info.minImageCount, n);
        }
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
    Result show(VeraFrame &frame, bool drawOverlay = false) {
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
        const bool withOverlay = drawOverlay && overlay.initialized();
        // A queue completion ticket does not establish present-engine consumption.
        // Reuse this semaphore only after acquiring this particular image again.
        frame.final_layout =
            withOverlay ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        frame.signal_binary = withOverlay ? overlay.readySemaphore(slot) : rendered[idx];
        pending[slot] = renderer.render(frame).value;
        if (withOverlay)
            overlay.submit(slot, images[idx], imageViews[idx], swapchainExtent, rendered[idx]);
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
    vera::viewer::FlyCamera camera;
    vera::viewer::CursorLock cursor;
    bool frozen = false;
    bool initialized = false;
    uint32_t index = 0, count = 0;
    uint32_t savedEffects = 15;
    void initialize(Options &o, Display &display) {
        if (display.streamed) {
            count = display.renderer.sceneStatus().camera_count;
            if (count) {
                if (!initialized) {
                    const std::string_view name = o.camera ? o.camera : "shotCam";
                    for (uint32_t i = 0; i < count; ++i)
                        if (display.renderer.camera(i).name == name) {
                            index = i;
                            break;
                        }
                }
                index = std::min(index, count - 1);
                camera.authored = display.renderer.camera(index);
                display.renderer.selectCamera(camera.authored->name);
            }
        }
        if (!initialized && o.frame.manual_camera)
            camera.takeControl(o.frame, o.initialPose);
        initialized = true;
    }
    void releaseCursor(SDL_Window *window) {
        cursor = {};
        SDL_SetWindowRelativeMouseMode(window, false);
    }
    void event(SDL_Window *window, const SDL_Event &e, bool focused, Options &o, Display *display) {
        auto &f = o.frame;
        if (f.work == VERA_WORLD) {
            const bool wasLocked = cursor.active();
            cursor.event(e, focused);
            if (cursor.active() != wasLocked) {
                if (!SDL_SetWindowRelativeMouseMode(window, cursor.active())) {
                    SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "Cannot change cursor lock: %s", SDL_GetError());
                    cursor = {};
                } else if (cursor.active() && !f.manual_camera) {
                    camera.takeControl(f);
                }
            }
            if (e.type == SDL_EVENT_MOUSE_MOTION && cursor.active())
                camera.turn(.003f * e.motion.xrel, .003f * e.motion.yrel);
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
            if (camera.authored)
                std::printf("--camera \"%s\" ", camera.authored->name);
            auto eye = f.manual_camera ? f.eye : camera.authored ? camera.authored->eye : route.eye;
            auto target = f.manual_camera   ? f.target
                          : camera.authored ? camera.authored->target
                                            : route.target;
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
            camera.paused = !camera.paused;
        if (key == SDL_SCANCODE_TAB) {
            releaseCursor(window);
            if (f.work != VERA_WORLD)
                f.work = f.work == VERA_SINGLE ? VERA_PATCHES : VERA_SINGLE;
            else if (f.manual_camera)
                f.manual_camera = 0;
            else
                camera.takeControl(f);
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
        const bool jump = key >= SDL_SCANCODE_F1 && key <= SDL_SCANCODE_F5;
        if (display && count &&
            (key == SDL_SCANCODE_LEFTBRACKET || key == SDL_SCANCODE_RIGHTBRACKET || jump)) {
            if (jump) {
                if (uint32_t(key - SDL_SCANCODE_F1) >= count)
                    return;
                index = uint32_t(key - SDL_SCANCODE_F1);
            } else
                index = (index + (key == SDL_SCANCODE_LEFTBRACKET ? count - 1 : 1)) % count;
            camera.authored = display->renderer.camera(index);
            display->renderer.selectCamera(camera.authored->name);
            f.camera_cut = 1;
            f.manual_camera = 0;
            releaseCursor(window);
        } else if (f.work == VERA_WORLD && jump) {
            f.seconds = 10.f * float(key - SDL_SCANCODE_F1);
            f.camera_cut = 1;
            f.manual_camera = 0;
            releaseCursor(window);
        }
        if (display && f.work == VERA_WORLD && (display->streamed || !(o.config.flags & VERA_RESIDENT)) &&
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
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD))
        std::cerr << "Gamepad input unavailable: " << SDL_GetError() << '\n';
    vera::viewer::Gamepads gamepads;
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
    vera::viewer::MenuState menu;
    double liveFps = 0.0;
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
            gamepads.deviceEvent(event);
            const bool focused = SDL_GetKeyboardFocus() == window.handle;
            if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
                event.key.scancode == SDL_SCANCODE_F8) {
                menu.open = !menu.open;
                if (menu.open)
                    nav.releaseCursor(window.handle);
                continue;
            }
            if (menu.open && display)
                display->overlay.processEvent(event);
            if (vera::viewer::quitRequested(event, focused)) {
                done = true;
            } else {
                const bool isMouse = event.type == SDL_EVENT_MOUSE_MOTION ||
                                     event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                                     event.type == SDL_EVENT_MOUSE_BUTTON_UP ||
                                     event.type == SDL_EVENT_MOUSE_WHEEL;
                const bool isKey = event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP;
                const bool blockMouse = menu.open && display && display->overlay.wantCaptureMouse();
                const bool blockKey = menu.open && display && display->overlay.wantCaptureKeyboard();
                if (!(isMouse && blockMouse) && !(isKey && blockKey))
                    nav.event(window.handle, event, focused, opts, display.get());
            }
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
            display = std::make_unique<Display>(opts);
            nav.initialize(opts, *display);
            if (!lights.empty())
                display->renderer.setPointLights(lights);
            if (cfg.flags & VERA_RESTIR_DI)
                display->renderer.setRestirDI(opts.reuseDirect);
            display->renderer.setRTQuality(menu.rtQuality);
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
        const float dt = std::min(.1f, std::chrono::duration<float>(now - last).count());
        nav.camera.step(frame, dt, gamepads.poll(SDL_GetKeyboardFocus() == window.handle));
        last = now;
        if (menu.open && display->overlay.initialized()) {
            vera::viewer::MenuTelemetry telemetry{};
            telemetry.fps = liveFps;
            telemetry.metrics = &display->stats;
            telemetry.config = &cfg;
            telemetry.frame = &frame;
            telemetry.presentation = display->presentation();
            telemetry.sparseGridName = vera::sparseGrid(cfg);
            telemetry.streamed = display->streamed;
            telemetry.paused = nav.camera.paused;
            telemetry.reuseDirect = opts.reuseDirect;
            telemetry.frozen = nav.frozen;
            telemetry.rtEnabled = (cfg.flags & VERA_ENABLE_RT) != 0;
            telemetry.sparseRT = (cfg.flags & VERA_SPARSE_RT) != 0;
            telemetry.restirDI = (cfg.flags & VERA_RESTIR_DI) != 0;
            const auto actions = display->overlay.buildUI(menu, telemetry);
            if (menu.qualityDirty) {
                display->renderer.setRTQuality(menu.rtQuality);
                frame.camera_cut = 1;
                menu.qualityDirty = false;
            }
            if (actions.togglePause)
                nav.camera.paused = !nav.camera.paused;
            if (actions.toggleCamera) {
                nav.releaseCursor(window.handle);
                if (frame.work != VERA_WORLD)
                    frame.work = frame.work == VERA_SINGLE ? VERA_PATCHES : VERA_SINGLE;
                else if (frame.manual_camera)
                    frame.manual_camera = 0;
                else
                    nav.camera.takeControl(frame);
                frame.camera_cut = 1;
            }
            if (actions.toggleRestirDI && (cfg.flags & VERA_RESTIR_DI)) {
                opts.reuseDirect = !opts.reuseDirect;
                display->renderer.setRestirDI(opts.reuseDirect);
            }
            if (actions.toggleStreaming && display->streamed) {
                nav.frozen = !nav.frozen;
                if (!vera_stream_control(display->renderer.get(), nav.frozen, 0))
                    throw std::runtime_error(vera_error());
                frame.camera_cut = 1;
            }
        }
        auto result = display->show(frame, menu.open);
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
            liveFps = sinceTitle / elapsed;
            char title[512];
            const auto &m = display->stats;
            const char *mode = cfg.scene ? (frame.manual_camera   ? "Fly"
                                            : nav.camera.authored ? nav.camera.authored->name
                                                                  : "Route")
                                         : (frame.work == VERA_SINGLE ? "Single mesh" : "Patches");
            if (cfg.scene) {
                const char *technique = display->streamed                 ? "v3 stream"
                                        : opts.reuseDirect                ? "Night ReSTIR DI"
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
                if (display->streamed) {
                    auto state = display->renderer.sceneStatus();
                    const auto offset = std::char_traits<char>::length(title);
                    std::snprintf(title + offset, sizeof(title) - offset, " | %s %u/%u | pages %u/%u",
                                  state.complete ? "groups" : "importing", state.completed_groups,
                                  state.total_groups, state.resident_pages, state.total_pages);
                }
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
