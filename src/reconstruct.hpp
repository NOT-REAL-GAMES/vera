#pragma once

#include <cstdint>
#include <glm/glm.hpp>
#include <memory>
#include <span>
#include <vulkan/vulkan.h>

namespace vera {

// One history per camera. Record and submit in order on a graphics+compute queue.
// Recreate after a resolution change, after all uses of this instance complete.
class Reconstruct {
  public:
    Reconstruct(VkPhysicalDevice physical, VkDevice device, VkExtent2D inputSize, VkExtent2D outputSize,
                std::span<const uint32_t> spirv);
    ~Reconstruct();
    Reconstruct(const Reconstruct &) = delete;
    Reconstruct &operator=(const Reconstruct &) = delete;

    // Jitter in input pixels. jitteredProjection assumes a positive-height viewport.
    static glm::vec2 jitter(uint32_t frame);
    static glm::mat4 jitteredProjection(const glm::mat4 &vp, VkExtent2D input, uint32_t frame);

    // Color is pre-exposed linear RGBA16F. Alpha holds 2*round(noise*15) + reactivity.
    // Optional per-object motion follows vera_render_with_motion. All inputs
    // must be sampled in SHADER_READ_ONLY_OPTIMAL. Output must
    // be a distinct RGBA8_UNORM storage view in GENERAL. Caller owns all three
    // external transitions and must wait before reusing each descriptor slot [0,3).
    // Pass *unjittered* matrices. Set reset for cuts, teleports and invalid history.
    // Presets 0/1/2 correspond to Performance, Balanced and Quality. 3 denoises
    // at native size. All calls on this object use the same queue in record order.
    void record(VkCommandBuffer cmd, uint32_t slot, VkImageView color, VkImageView depth, VkImageView output,
                const glm::mat4 &previousViewProjection, const glm::mat4 &currentViewProjection,
                uint32_t frame, uint32_t preset, bool reset, bool jittered = false,
                VkImageView motion = VK_NULL_HANDLE, bool denoised = false);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace vera
