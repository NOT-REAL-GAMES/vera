#pragma once

#include <cstdint>
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <memory>
#include <span>
#include <vector>
#include <vulkan/vulkan.h>

namespace vera {
struct Context;
namespace assets {
struct Scene;
}

// Immutable, CPU-only hierarchy built alongside the scene's index buffer.
// All nodes keep the uploaded triangle order, including across skipped groups.
class AtlasClusters final {
  public:
    AtlasClusters() = default;
    explicit AtlasClusters(const assets::Scene &scene, std::span<const std::uint32_t> uploadedIndices = {});
    void draw(VkCommandBuffer cmd, glm::vec3 origin, unsigned face) const;
    // Optionally restrict the draws to uploaded indices in [begin, end).
    void drawFrustum(VkCommandBuffer cmd, const glm::mat4 &vp, std::uint32_t begin = 0,
                     std::uint32_t end = UINT32_MAX) const;

  private:
    struct Node {
        glm::vec3 lo, hi;
        // Every subtree spans a contiguous range in the scene index buffer.
        // 'next' skips the entire subtree in the flattened traversal.
        std::uint32_t first, count, next;
        bool visible(glm::vec3 eye, unsigned face) const;
    };
    enum class Action { Skip, Descend, Draw };
    template <class Classify>
    void traverse(VkCommandBuffer cmd, const Classify &classify, std::uint32_t begin = 0,
                  std::uint32_t end = UINT32_MAX) const;
    std::vector<Node> nodes_;
};

// One camera/graphics queue. Each slot must be idle before recording it again.
// Binding 10 is the sampled D32 page atlas and binding 11 is its lookup table.
class Atlas final {
  public:
    Atlas(Context &context, VkPipelineLayout layout);
    ~Atlas();
    Atlas(const Atlas &) = delete;
    Atlas &operator=(const Atlas &) = delete;
    // Publish the slot bindings before the actor deformation pass binds the same set.
    void bind(std::uint32_t slot, VkDescriptorSet set);
    void record(VkCommandBuffer cmd, std::uint32_t slot, VkDescriptorSet set, VkBuffer vertices,
                VkBuffer indices, const assets::Scene &scene, glm::vec3 eye, glm::vec3 forward,
                const AtlasClusters &clusters, bool enabled = true);
    std::uint32_t refreshedPages() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace vera
