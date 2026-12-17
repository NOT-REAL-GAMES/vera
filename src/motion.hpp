#pragma once

#include "core.hpp"
#include <glm/glm.hpp>
#include <memory>
#include <span>

namespace vera {

// Computes internal object-motion vectors for actors into an RGBA32F input-resolution image.
class MotionVectors {
  public:
    MotionVectors(Context &, VkExtent2D input, std::span<const std::uint32_t> spirv);
    ~MotionVectors();
    MotionVectors(const MotionVectors &) = delete;
    MotionVectors &operator=(const MotionVectors &) = delete;

    // visibility and output must be in SHADER_READ_ONLY_OPTIMAL and GENERAL layouts.
    void record(VkCommandBuffer cmd, uint32_t slot, VkImageView visibility, VkImageView output,
                VkBuffer currentVertices, VkBuffer previousVertices, VkBuffer indices,
                const glm::mat4 &currentRenderVP, const glm::mat4 &currentVP, const glm::mat4 &previousVP,
                bool validPrevious);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace vera
