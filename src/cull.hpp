#pragma once
#include <cstdint>
#include <glm/glm.hpp>
#include <memory>
#include <span>
#include <vera/assets.hpp>
#include <vulkan/vulkan.h>

namespace vera {

// One immutable scene snapshot. Construction performs no queue operations.
// Record on the same graphics + compute queue as draw. A slot may be reused
// after the previous draw on that slot has completed.
class Culler {
  public:
    static constexpr uint32_t trianglesPerCluster = 128;
    static constexpr uint32_t slots = 3;
    // With primitiveBase, firstInstance encodes firstIndex / 3 so fragments
    // can recover a scene-global triangle ID. Requires drawIndirectFirstInstance.
    // Passing materials requests smaller cutout groups and near-first ordering
    // for compact draws, with or without primitiveBase. Source triangle
    // indices stay unchanged.
    // solidMaterials holds one flag per material that is nonzero when no
    // fragment of it can be rejected. Clusters using only such materials then
    // form the solid part and all others the masked part, so a caller can
    // draw the solid part with a pipeline that never discards.
    Culler(VkPhysicalDevice physical, VkDevice device, std::span<const uint32_t> spirv,
           std::span<const assets::Vertex> vertices, std::span<const uint32_t> indices,
           bool useIndirectCount = false, bool primitiveBase = false, VkExtent2D depthExtent = {},
           std::span<const assets::Material> materials = {}, std::span<const uint8_t> solidMaterials = {});
    ~Culler();
    Culler(const Culler &) = delete;
    Culler &operator=(const Culler &) = delete;

    // Supply the exact raster projection including any subpixel shift.
    void record(VkCommandBuffer cmd, const glm::mat4 &viewProjection, uint32_t slot,
                VkImageView depth = VK_NULL_HANDLE);
    // With hierarchical culling, record/draw submit the near bin. Call retest
    // with the same matrix and slot after transitioning that frame's depth
    // to shader read-only, then draw the far bin with LOAD on both attachments.
    [[nodiscard]] bool hierarchical() const noexcept;
    void retest(VkCommandBuffer cmd, const glm::mat4 &viewProjection, uint32_t slot);
    // Bind an indexed graphics pipeline, scene vertex and uint32 index buffers
    // first. Part::all submits the solid part before the masked part.
    enum class Part { all, solid, masked };
    void draw(VkCommandBuffer cmd, uint32_t slot, Part part = Part::all) const;
    // True when constructed with solidMaterials.
    [[nodiscard]] bool split() const noexcept;
    [[nodiscard]] uint32_t solidClusters() const noexcept;
    [[nodiscard]] uint32_t clusters() const noexcept;
    [[nodiscard]] VkDeviceSize allocatedBytes() const noexcept;
    [[nodiscard]] bool compact() const noexcept;
    // True when compact draws are ranked near to far.
    [[nodiscard]] bool nearFirst() const noexcept;

    // Optional untimed readback. Target needs TRANSFER_DST and 4 + 20*clusters()
    // bytes. Compact mode writes a count followed by that many indirect commands.
    // Sparse mode writes a zero count and one command per cluster. With
    // solidMaterials the count covers the solid part only, the masked commands
    // start at record solidClusters() and their count follows the last record,
    // so the target needs four more bytes.
    void copyCommands(VkCommandBuffer cmd, uint32_t slot, VkBuffer target) const;

  private:
    void dispatch(VkCommandBuffer cmd, const glm::mat4 &viewProjection, uint32_t slot, bool late);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace vera
