#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace vera {

namespace assets {
struct Scene;
}

// One immutable residency snapshot. The caller owns the scene buffers, enables
// bufferDeviceAddress, synchronization2, accelerationStructure and rayQuery,
// and keeps this object and its inputs alive through the last query.
class Rays final {
  public:
    // For deterministic mixtures of opaque and cutout materials, group the
    // larger class first so two BLAS geometries share one primitive stride.
    // Empty means use the original order. Upload the same order for drawing,
    // culling and ray queries, keeping the streaming snapshot immutable.
    static std::vector<std::uint32_t> partition(const assets::Scene &scene);
    // One flag per material, nonzero when every sample is proven to pass the
    // coverage test and none is transmissive. Raster passes may then draw it
    // without a coverage shader. Unproven materials keep the exact test.
    static std::vector<std::uint8_t> solidMaterials(const assets::Scene &scene);

    enum class MeshletProfile { none, night, sparse };

    // Pass the matching CPU snapshot to let the builder classify opaque runs.
    // A null snapshot keeps the entire geometry available for alpha testing.
    // Indices refer to CPU vertices. An optional mapping gives their GPU indices.
    Rays(VkPhysicalDevice physical, VkDevice device, VkBuffer vertices, std::uint32_t vertexCount,
         VkBuffer indices, std::uint32_t indexCount, const assets::Scene *scene = nullptr,
         std::span<const std::uint32_t> uploadedIndices = {}, bool opacityMicromap = false,
         MeshletProfile profile = MeshletProfile::none, std::span<const std::uint32_t> mapping = {});
    ~Rays();
    Rays(const Rays &) = delete;
    Rays &operator=(const Rays &) = delete;

    // Record once on a graphics + compute queue after the scene upload barrier.
    // Includes the build-to-build and build-to-fragment dependencies. No submit.
    void record(VkCommandBuffer commands, bool raygen = false);
    // Call after the build submission completes. Future frames only read the AS.
    void releaseBuildInputs(uint32_t slot) noexcept;
#if VERA_HAS_HITCOMPACT
    void tryCompact(VkCommandBuffer commands, uint32_t slot);
#endif
    [[nodiscard]] VkAccelerationStructureKHR tlas() const;
    [[nodiscard]] std::span<const VkAccelerationStructureInstanceKHR> instances() const;
    [[nodiscard]] VkDeviceSize allocatedBytes() const;
#if VERA_OPT_CLASLOCAL || VERA_OPT_HITORDER
    [[nodiscard]] std::vector<uint32_t> takeClusterOrder();
#endif
#if VERA_OPT_CLAS && (!VERA_OPT_CLASLOCAL || VERA_CLUSTER_AUDIT)
    [[nodiscard]] VkDescriptorBufferInfo sourceMap() const;
#endif

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Updatable BLASes for the combined actor vertex/index buffers plus one TLAS
// holding the static instances first and one actor instance per actor after.
// Every frame slot owns a separate BLAS set, TLAS, instance buffer and scratch.
// Actor instances carry actorInstanceBit | triangleBase in their 24-bit
// instanceCustomIndex; static instances must leave that bit clear.
inline constexpr std::uint32_t actorInstanceBit = 0x800000u;
inline constexpr std::uint32_t actorTriangleMask = 0x7fffffu;
class ActorRays final {
  public:
    struct Part {
        std::uint32_t indexOffset{};
        std::uint32_t indexCount{};
        std::uint32_t triangleBase{};
    };
    ActorRays(VkPhysicalDevice physical, VkDevice device, VkBuffer actorIndices, VkBuffer actorVertices,
              std::uint32_t vertexCount, std::span<const Part> parts, std::uint32_t slots);
    ~ActorRays();
    ActorRays(const ActorRays &) = delete;
    ActorRays &operator=(const ActorRays &) = delete;
    // Record this slot's actor BLAS builds/updates from outputVertices and
    // rebuild its TLAS over staticInstances followed by the actor instances.
    // visible is empty (all visible) or one flag per part; hidden parts get a
    // zero instance mask.
    void record(VkCommandBuffer commands, std::uint32_t slot, VkBuffer outputVertices,
                std::span<const VkAccelerationStructureInstanceKHR> staticInstances,
                std::span<const std::uint8_t> visible = {});
    // Force full BLAS builds instead of refits on each slot's next record,
    // e.g. after a teleport where a refit would degrade badly.
    void requestRebuild() noexcept;
    [[nodiscard]] VkAccelerationStructureKHR tlas(std::uint32_t slot) const;
    [[nodiscard]] VkDeviceSize allocatedBytes() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace vera
