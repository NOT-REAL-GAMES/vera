#pragma once
#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>
#include <vera/vera.hpp>

#include <array>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace vera::viewer {

struct MenuState {
    bool open = false;
    std::array<uint32_t, 4> rtQuality{VERA_RT_MEDIUM, VERA_RT_MEDIUM, VERA_RT_MEDIUM, VERA_RT_MEDIUM};
    bool qualityDirty = false;
};

struct MenuActions {
    bool togglePause = false;
    bool toggleCamera = false;
    bool toggleRestirDI = false;
    bool toggleStreaming = false;
};

struct MenuTelemetry {
    double fps = 0.0;
    const VeraMetrics *metrics = nullptr;
    const VeraConfig *config = nullptr;
    const VeraFrame *frame = nullptr;
    const char *presentation = "";
    const char *sparseGridName = "";
    bool streamed = false;
    bool paused = false;
    bool reuseDirect = false;
    bool frozen = false;
    bool rtEnabled = false;
    bool sparseRT = false;
    bool restirDI = false;
};

class ImGuiOverlay {
    VkDevice device_{};
    VkQueue queue_{};
    VkCommandPool pool_{};
    std::array<VkCommandBuffer, VERA_IN_FLIGHT> cmds_{};
    std::array<VkFence, VERA_IN_FLIGHT> fences_{};
    std::array<VkSemaphore, VERA_IN_FLIGHT> ready_{};
    bool initialized_ = false;

    static void checkVk(VkResult r, const char *op) {
        if (r != VK_SUCCESS)
            throw std::runtime_error(std::string("ImGui ") + op + " failed with VkResult " + std::to_string(r));
    }

    static bool qualitySelector(const char *label, const char *detail, uint32_t &value) {
        static constexpr const char *names[4] = {"Off", "Low", "Med", "High"};
        bool changed = false;
        ImGui::PushID(label);
        ImGui::TextUnformatted(label);
        ImGui::SameLine(112.f);
        for (uint32_t tier = 0; tier < 4; ++tier) {
            if (tier > 0)
                ImGui::SameLine(0.f, 4.f);
            const bool active = (value == tier);
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.50f, 0.82f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.28f, 0.58f, 0.90f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.18f, 0.44f, 0.74f, 1.0f));
            }
            if (ImGui::SmallButton(names[tier])) {
                if (value != tier) {
                    value = tier;
                    changed = true;
                }
            }
            if (active)
                ImGui::PopStyleColor(3);
        }
        if (detail && *detail) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.66f, 0.70f, 0.76f, 1.0f));
            ImGui::Text("  %s", detail);
            ImGui::PopStyleColor();
        }
        ImGui::PopID();
        return changed;
    }

    static const char *shadowDetail(uint32_t q) {
        switch (q) {
        case VERA_RT_OFF: return "Raster shadow map only (0 rays)";
        case VERA_RT_LOW: return "64 m range, half-rate temporal reuse";
        case VERA_RT_MEDIUM: return "500 m hard sun ray (default)";
        default: return "500 m 2-ray soft sun penumbra";
        }
    }
    static const char *reflectionDetail(uint32_t q) {
        switch (q) {
        case VERA_RT_OFF: return "Analytic sky/ambient fallback (0 rays)";
        case VERA_RT_LOW: return "Glossy only (roughness < 0.45), 48 m";
        case VERA_RT_MEDIUM: return "All surfaces, 250 m (default)";
        default: return "500 m, 2-ray glossy average";
        }
    }
    static const char *aoDetail(uint32_t q) {
        switch (q) {
        case VERA_RT_OFF: return "Disabled (0 rays)";
        case VERA_RT_LOW: return "0.8 m short-radius occlusion";
        case VERA_RT_MEDIUM: return "1.3 m standard occlusion (default)";
        default: return "2.0 m 2-ray hemisphere occlusion";
        }
    }
    static const char *giDetail(uint32_t q) {
        switch (q) {
        case VERA_RT_OFF: return "Hemisphere sky ambient (0 rays)";
        case VERA_RT_LOW: return "32 m range, half-rate temporal reuse";
        case VERA_RT_MEDIUM: return "250 m 1-ray diffuse bounce (default)";
        default: return "250 m 2-ray diffuse bounce";
        }
    }

  public:
    ImGuiOverlay() = default;
    ~ImGuiOverlay() { shutdown(); }
    ImGuiOverlay(const ImGuiOverlay &) = delete;
    ImGuiOverlay &operator=(const ImGuiOverlay &) = delete;

    bool initialized() const noexcept { return initialized_; }

    void init(SDL_Window *window, const VeraBackend &gpu, VkFormat swapchainFormat,
              uint32_t minImageCount, uint32_t imageCount) {
        shutdown();
        device_ = gpu.device;
        queue_ = gpu.queue;

        VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = gpu.family;
        checkVk(vkCreateCommandPool(device_, &poolInfo, nullptr, &pool_), "create command pool");

        VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc.commandPool = pool_;
        alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc.commandBufferCount = VERA_IN_FLIGHT;
        checkVk(vkAllocateCommandBuffers(device_, &alloc, cmds_.data()), "allocate command buffers");

        VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VkSemaphoreCreateInfo semInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (uint32_t i = 0; i < VERA_IN_FLIGHT; ++i) {
            checkVk(vkCreateFence(device_, &fenceInfo, nullptr, &fences_[i]), "create fence");
            checkVk(vkCreateSemaphore(device_, &semInfo, nullptr, &ready_[i]), "create semaphore");
        }

        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        ImGui::StyleColorsDark();
        ImGuiStyle &style = ImGui::GetStyle();
        style.WindowRounding = 6.0f;
        style.FrameRounding = 4.0f;
        style.WindowBorderSize = 1.0f;
        style.Colors[ImGuiCol_WindowBg] = ImVec4(0.08f, 0.09f, 0.11f, 0.88f);

        if (!ImGui_ImplSDL3_InitForVulkan(window))
            throw std::runtime_error("ImGui_ImplSDL3_InitForVulkan failed");

        VkPipelineRenderingCreateInfoKHR renderingInfo{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR};
        renderingInfo.colorAttachmentCount = 1;
        renderingInfo.pColorAttachmentFormats = &swapchainFormat;

        ImGui_ImplVulkan_InitInfo initInfo{};
        initInfo.ApiVersion = VK_API_VERSION_1_3;
        initInfo.Instance = gpu.instance;
        initInfo.PhysicalDevice = gpu.physical;
        initInfo.Device = gpu.device;
        initInfo.QueueFamily = gpu.family;
        initInfo.Queue = gpu.queue;
        initInfo.DescriptorPoolSize = 16;
        initInfo.MinImageCount = minImageCount;
        initInfo.ImageCount = imageCount;
        initInfo.UseDynamicRendering = true;
        initInfo.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
        initInfo.PipelineInfoMain.PipelineRenderingCreateInfo = renderingInfo;
        if (!ImGui_ImplVulkan_Init(&initInfo))
            throw std::runtime_error("ImGui_ImplVulkan_Init failed");

        initialized_ = true;
    }

    void shutdown() noexcept {
        if (!initialized_)
            return;
        if (device_)
            vkDeviceWaitIdle(device_);
        ImGui_ImplVulkan_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        for (uint32_t i = 0; i < VERA_IN_FLIGHT; ++i) {
            if (ready_[i])
                vkDestroySemaphore(device_, ready_[i], nullptr);
            if (fences_[i])
                vkDestroyFence(device_, fences_[i], nullptr);
            ready_[i] = VK_NULL_HANDLE;
            fences_[i] = VK_NULL_HANDLE;
        }
        if (pool_) {
            vkDestroyCommandPool(device_, pool_, nullptr);
            pool_ = VK_NULL_HANDLE;
        }
        device_ = VK_NULL_HANDLE;
        queue_ = VK_NULL_HANDLE;
        initialized_ = false;
    }

    void processEvent(const SDL_Event &e) {
        if (initialized_)
            ImGui_ImplSDL3_ProcessEvent(&e);
    }

    bool wantCaptureMouse() const noexcept {
        return initialized_ && ImGui::GetIO().WantCaptureMouse;
    }
    bool wantCaptureKeyboard() const noexcept {
        return initialized_ && ImGui::GetIO().WantCaptureKeyboard;
    }

    VkSemaphore readySemaphore(uint32_t slot) const noexcept { return ready_[slot]; }

    MenuActions buildUI(MenuState &state, const MenuTelemetry &t) {
        MenuActions actions{};
        if (!initialized_ || !state.open)
            return actions;

        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();

        ImGui::SetNextWindowPos(ImVec2(14.f, 14.f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(350.f, 0.f), ImGuiCond_FirstUseEver);
        if (ImGui::Begin("Vera RT Options (F8)", &state.open, ImGuiWindowFlags_AlwaysAutoResize)) {
            if (t.config && t.metrics) {
                ImGui::Text("%.1f FPS  |  GPU %.2f ms  |  %ux%u", t.fps, t.metrics->gpu_ms,
                            t.config->width, t.config->height);
                ImGui::Text("Vis %.2f ms  |  Light %.2f ms  |  Glass %.2f ms",
                            t.metrics->visibility_ms, t.metrics->lighting_ms, t.metrics->glass_ms);
                ImGui::Text("Pipeline: %s%s%s  |  %s",
                            t.sparseRT ? "Sparse RT " : (t.rtEnabled ? "Full-rate RT" : "Raster"),
                            t.sparseRT ? t.sparseGridName : "",
                            (t.config->flags & VERA_DENOISE_RT) ? " (denoised)" : "",
                            t.presentation);
            }

            if (t.rtEnabled) {
                ImGui::Separator();
                ImGui::TextUnformatted("Presets");
                auto applyPreset = [&](uint32_t sh, uint32_t rf, uint32_t ao, uint32_t gi) {
                    const std::array<uint32_t, 4> next{sh, rf, ao, gi};
                    if (state.rtQuality != next) {
                        state.rtQuality = next;
                        state.qualityDirty = true;
                    }
                };
                if (ImGui::SmallButton("RT Off"))
                    applyPreset(VERA_RT_OFF, VERA_RT_OFF, VERA_RT_OFF, VERA_RT_OFF);
                ImGui::SameLine();
                if (ImGui::SmallButton("No Refl+GI"))
                    applyPreset(VERA_RT_MEDIUM, VERA_RT_OFF, VERA_RT_MEDIUM, VERA_RT_OFF);
                ImGui::SameLine();
                if (ImGui::SmallButton("Low"))
                    applyPreset(VERA_RT_LOW, VERA_RT_LOW, VERA_RT_LOW, VERA_RT_LOW);
                ImGui::SameLine();
                if (ImGui::SmallButton("Balanced"))
                    applyPreset(VERA_RT_MEDIUM, VERA_RT_MEDIUM, VERA_RT_MEDIUM, VERA_RT_MEDIUM);
                ImGui::SameLine();
                if (ImGui::SmallButton("High"))
                    applyPreset(VERA_RT_HIGH, VERA_RT_HIGH, VERA_RT_HIGH, VERA_RT_HIGH);

                ImGui::Separator();
                ImGui::TextUnformatted("Per-Effect RT Quality");
                if (qualitySelector("RT Shadows", shadowDetail(state.rtQuality[0]), state.rtQuality[0]))
                    state.qualityDirty = true;
                if (qualitySelector("RT Reflections", reflectionDetail(state.rtQuality[1]), state.rtQuality[1]))
                    state.qualityDirty = true;
                if (qualitySelector("RT AO", aoDetail(state.rtQuality[2]), state.rtQuality[2]))
                    state.qualityDirty = true;
                if (qualitySelector("RT GI", giDetail(state.rtQuality[3]), state.rtQuality[3]))
                    state.qualityDirty = true;
            } else {
                ImGui::Separator();
                ImGui::TextDisabled("Ray tracing is disabled for this session.");
            }

            ImGui::Separator();
            if (ImGui::SmallButton(t.paused ? "Resume (Space)" : "Pause (Space)"))
                actions.togglePause = true;
            ImGui::SameLine();
            if (ImGui::SmallButton("Toggle Camera (Tab)"))
                actions.toggleCamera = true;
            if (t.restirDI) {
                ImGui::SameLine();
                if (ImGui::SmallButton(t.reuseDirect ? "ReSTIR DI: On" : "ReSTIR DI: Off"))
                    actions.toggleRestirDI = true;
            }
            if (t.streamed) {
                if (ImGui::SmallButton(t.frozen ? "Resume Streaming (P)" : "Pause Streaming (P)"))
                    actions.toggleStreaming = true;
            }
        }
        ImGui::End();
        ImGui::Render();
        return actions;
    }

    void submit(uint32_t slot, VkImage swapchainImage, VkImageView swapchainView, VkExtent2D extent,
                VkSemaphore signalPresent) {
        checkVk(vkWaitForFences(device_, 1, &fences_[slot], VK_TRUE, UINT64_MAX), "wait fence");
        checkVk(vkResetFences(device_, 1, &fences_[slot]), "reset fence");

        VkCommandBuffer cmd = cmds_[slot];
        checkVk(vkResetCommandBuffer(cmd, 0), "reset command buffer");
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        checkVk(vkBeginCommandBuffer(cmd, &begin), "begin command buffer");

        VkRenderingAttachmentInfo colorAttachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        colorAttachment.imageView = swapchainView;
        colorAttachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea = {{0, 0}, extent};
        rendering.layerCount = 1;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachments = &colorAttachment;

        vkCmdBeginRendering(cmd, &rendering);
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
        vkCmdEndRendering(cmd);

        VkImageMemoryBarrier2 toPresent{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        toPresent.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        toPresent.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        toPresent.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
        toPresent.dstAccessMask = 0;
        toPresent.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        toPresent.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        toPresent.image = swapchainImage;
        toPresent.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &toPresent;
        vkCmdPipelineBarrier2(cmd, &dep);

        checkVk(vkEndCommandBuffer(cmd), "end command buffer");

        VkSemaphoreSubmitInfo waitInfo{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        waitInfo.semaphore = ready_[slot];
        waitInfo.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

        VkCommandBufferSubmitInfo cmdInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        cmdInfo.commandBuffer = cmd;

        VkSemaphoreSubmitInfo sigInfo{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        sigInfo.semaphore = signalPresent;
        sigInfo.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

        VkSubmitInfo2 sub{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        sub.waitSemaphoreInfoCount = 1;
        sub.pWaitSemaphoreInfos = &waitInfo;
        sub.commandBufferInfoCount = 1;
        sub.pCommandBufferInfos = &cmdInfo;
        sub.signalSemaphoreInfoCount = 1;
        sub.pSignalSemaphoreInfos = &sigInfo;
        checkVk(vkQueueSubmit2(queue_, 1, &sub, fences_[slot]), "submit overlay");
    }
};

} // namespace vera::viewer
