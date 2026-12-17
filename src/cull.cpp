#include "cull.hpp"
#include "core.hpp"
#include "cullOrdered.hpp"
#if VERA_OPT_HIZ
#include "cullHiZ.hpp"
#include "reduceHiZ.hpp"
#endif

#include <array>
#include <cstring>
#include <limits>

namespace vera {
namespace {
constexpr uint32_t stride = Culler::trianglesPerCluster * 3u;
constexpr uint32_t groupSize = 64;
constexpr uint32_t commandSize = sizeof(VkDrawIndexedIndirectCommand);
static_assert(commandSize == 20);
constexpr VkDeviceSize countSize = sizeof(uint32_t);
constexpr uint32_t depthBins = 16; // VERA_DEPTH_BINS in cullOrdered
// One histogram per draw class. A rank shares its word with a five-bit bin.
constexpr VkDeviceSize histogramBytes = 2 * depthBins * countSize;
constexpr uint32_t maxRanked = 1u << 27;

struct Bounds {
    glm::vec3 low;
    uint32_t first;
    glm::vec3 high;
    uint32_t count;
};

struct Frustum {
    glm::vec4 planes[6];
    uint32_t clusters, solid, groupsX, compact, unused, primitiveStride;
    uint32_t reserved[2];
};
static_assert(sizeof(Bounds) == 32 && offsetof(Bounds, first) == 12 && offsetof(Bounds, count) == 28);
static_assert(sizeof(Frustum) == 128 && offsetof(Frustum, clusters) == 96);

// With solidMaterials, clusters made only of those materials move to the
// front in their original order. Returns that count, or every cluster.
std::vector<Bounds> clusterBounds(std::span<const assets::Vertex> vertices, std::span<const uint32_t> indices,
                                  std::span<const assets::Material> materials,
                                  std::span<const uint8_t> solidMaterials, uint32_t &solidClusters) {
    require(!indices.empty() && indices.size() % 3 == 0 && indices.size() <= UINT32_MAX,
            "Culling requires a nonempty uint32 triangle list");
    std::vector<Bounds> result;
    result.reserve(1 + (indices.size() - 1) / stride);
    std::vector<uint8_t> masked;
    for (size_t first = 0; first < indices.size();) {
        // The RT partition groups cutouts together. A mixed cluster at a
        // boundary only affects ordering granularity, never coverage.
        uint32_t step = stride;
        if (!materials.empty()) {
            require(indices[first] < vertices.size(), "Cluster references a missing vertex");
            const auto material = vertices[indices[first]].material;
            require(material < materials.size(), "Cluster references a missing material");
            // A material proven solid needs no finer ordering, whatever its cutoff.
            const bool solid = material < solidMaterials.size() && solidMaterials[material];
            if (materials[material].values[assets::Material::alpha_cutoff] != 0 && !solid)
                step = 32 * 3;
        }
        const auto count = std::min(step, uint32_t(indices.size() - first));
        constexpr float maxCoord = std::numeric_limits<float>::max();
        glm::vec3 low(maxCoord), high(-maxCoord);
        for (auto i : indices.subspan(first, count)) {
            require(i < vertices.size(), "Cluster references a missing vertex");
            const auto *v = vertices[i].position;
            const glm::vec3 point(v[0], v[1], v[2]);
            require(std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]),
                    "Non-finite position in cluster");
            low = glm::min(low, point);
            high = glm::max(high, point);
        }
        if (!solidMaterials.empty()) {
            bool solid = true;
            for (uint32_t i = 0; i < count && solid; i += 3) {
                const auto material = vertices[indices[first + i]].material;
                solid = material < solidMaterials.size() && solidMaterials[material];
            }
            masked.push_back(!solid);
        }
        result.push_back({low, uint32_t(first), high, count});
        first += count;
    }
    solidClusters = uint32_t(result.size());
    if (!masked.empty()) {
        std::vector<Bounds> grouped(result.size());
        solidClusters = uint32_t(std::ranges::count(masked, 0));
        size_t next[2] = {0, solidClusters};
        for (size_t i = 0; i < result.size(); ++i)
            grouped[next[masked[i]]++] = result[i];
        result = std::move(grouped);
    }
    return result;
}

// Immutable bounds can be prepared in a worker thread without queue access.
// Indirect output buffers stay on device, independently for each frame slot.
struct Storage {
    Handle<VkDeviceMemory, vkFreeMemory> memory;
    Handle<VkBuffer, vkDestroyBuffer> buffer;
    VkDeviceSize bytes = 0;
    void make(VkDevice d, const VkPhysicalDeviceMemoryProperties &mem, VkDeviceSize size,
              const void *data = nullptr) {
        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = size;
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        if (!data)
            info.usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                          VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VK(vkCreateBuffer(d, &info, nullptr, buffer.put(d)));
        VkMemoryRequirements need;
        vkGetBufferMemoryRequirements(d, buffer, &need);
        const VkMemoryPropertyFlags required =
            data ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                 : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        uint32_t selected = mem.memoryTypeCount;
        for (uint32_t i = 0; i < mem.memoryTypeCount; ++i) {
            const auto flags = mem.memoryTypes[i].propertyFlags;
            if ((need.memoryTypeBits & (1u << i)) && (flags & required) == required) {
                selected = i;
                if (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
                    break;
            }
        }
        require(selected < mem.memoryTypeCount, "No matching culling memory type");
        const VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, need.size,
                                         selected};
        VK(vkAllocateMemory(d, &alloc, nullptr, memory.put(d)));
        VK(vkBindBufferMemory(d, buffer, memory, 0));
        bytes = need.size;
        if (data) {
            void *p = nullptr;
            VK(vkMapMemory(d, memory, 0, size, 0, &p));
            std::memcpy(p, data, size);
            vkUnmapMemory(d, memory);
        }
    }
};

void barrier(VkCommandBuffer cmd, VkBuffer buffer, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
             VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess) {
    VkBufferMemoryBarrier2 sync{};
    sync.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
    sync.srcStageMask = srcStage;
    sync.srcAccessMask = srcAccess;
    sync.dstStageMask = dstStage;
    sync.dstAccessMask = dstAccess;
    sync.srcQueueFamilyIndex = sync.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    sync.buffer = buffer;
    sync.size = VK_WHOLE_SIZE;
    VkDependencyInfo dep{};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.bufferMemoryBarrierCount = 1;
    dep.pBufferMemoryBarriers = &sync;
    vkCmdPipelineBarrier2(cmd, &dep);
}
} // namespace

struct Culler::Impl {
    uint32_t count{}, solid{}, maxDraws{}, groupsX{}, groupsY{}, primitiveStride{};
    bool compact = false, ordered = false, split = false;
    Storage bounds, commands[slots];
    VkDeviceSize commandBytes{}, total{};
    SetLayout setLayout;
    Pool pool;
    Layout layout;
    Pipeline pipeline;
    VkDescriptorSet sets[slots]{};
    struct Pyramid {
        VkDevice device{};
        VkExtent2D extent{};
        Storage levels[slots];
        Pipeline reduce;
    };
    std::unique_ptr<Pyramid> pyramid;
};

Culler::Culler(VkPhysicalDevice physical, VkDevice device, std::span<const uint32_t> spirv,
               std::span<const assets::Vertex> vertices, std::span<const uint32_t> indices,
               bool useIndirectCount, bool primitiveBase, [[maybe_unused]] VkExtent2D depthExtent,
               std::span<const assets::Material> materials, std::span<const uint8_t> solidMaterials)
    : impl_(std::make_unique<Impl>()) {
    require(physical && device && !spirv.empty(), "Invalid culling configuration");
    auto &p = *impl_;
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physical, &props);
    const auto &limits = props.limits;
    p.maxDraws = limits.maxDrawIndirectCount;
    p.ordered = useIndirectCount && !materials.empty();
    p.split = !solidMaterials.empty();
    auto boxes = clusterBounds(vertices, indices, p.ordered ? materials : std::span<const assets::Material>{},
                               solidMaterials, p.solid);
    if (p.ordered && (boxes.size() > p.maxDraws || boxes.size() >= maxRanked ||
                      boxes.size() * sizeof(Bounds) > limits.maxStorageBufferRange ||
                      2 * countSize + boxes.size() * (commandSize + countSize) + histogramBytes >
                          limits.maxStorageBufferRange)) {
        p.ordered = false;
        boxes = clusterBounds(vertices, indices, {}, solidMaterials, p.solid);
    }
    p.count = static_cast<uint32_t>(boxes.size());
    p.compact = useIndirectCount && p.count <= p.maxDraws;
    p.primitiveStride = primitiveBase ? trianglesPerCluster : 0u;
    const uint32_t groups = (p.count + groupSize - 1) / groupSize;
    p.groupsX = std::min(groups, limits.maxComputeWorkGroupCount[0]);
    p.groupsY = 1 + (groups - 1) / p.groupsX;
    p.commandBytes = countSize + VkDeviceSize(p.count) * commandSize;
    // Keep the public readback layout. The second class count, the histograms
    // and one bin/rank word per cluster live after the commands and are
    // private to this frame slot.
    auto bufferBytes = p.commandBytes + countSize;
    if (p.ordered) {
        bufferBytes += histogramBytes + countSize * p.count;
        spirv = spv::cullOrdered;
    }
    const VkDeviceSize boundsBytes = boxes.size() * sizeof(Bounds);
    require(p.groupsY <= limits.maxComputeWorkGroupCount[1] &&
                std::max(boundsBytes, bufferBytes) <= limits.maxStorageBufferRange,
            "Culling buffers exceed device limits");
    VkPhysicalDeviceMemoryProperties mem;
    vkGetPhysicalDeviceMemoryProperties(physical, &mem);
    p.bounds.make(device, mem, boundsBytes, boxes.data());
    p.total = p.bounds.bytes;
    for (auto &slot : p.commands) {
        slot.make(device, mem, bufferBytes);
        p.total += slot.bytes;
    }

#if VERA_OPT_HIZ
    if (!p.ordered && p.compact && primitiveBase && depthExtent.width && depthExtent.height) {
        const auto tiles = [&](uint32_t side) {
            return VkDeviceSize((depthExtent.width + side - 1) / side) *
                   ((depthExtent.height + side - 1) / side);
        };
        const VkDeviceSize size = (tiles(8) + tiles(32)) * sizeof(float);
        if (size <= limits.maxStorageBufferRange &&
            (depthExtent.width + 31) / 32 <= limits.maxComputeWorkGroupCount[0] &&
            (depthExtent.height + 31) / 32 <= limits.maxComputeWorkGroupCount[1]) {
            auto pyramid = std::make_unique<Impl::Pyramid>();
            pyramid->device = device;
            pyramid->extent = depthExtent;
            for (auto &slot : pyramid->levels) {
                slot.make(device, mem, size);
                p.total += slot.bytes;
            }
            p.pyramid = std::move(pyramid);
            spirv = spv::cullHiZ;
        }
    }
#endif
    constexpr auto storage = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    constexpr auto stage = VK_SHADER_STAGE_COMPUTE_BIT;
    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, storage, 1, stage, nullptr},
        {1, storage, 1, stage, nullptr},
        {2, storage, 1, stage, nullptr},
        {3, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, stage, nullptr}};
    const VkDescriptorSetLayoutCreateInfo dsInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr,
                                                 0, p.pyramid ? 4u : 2u, bindings};
    VK(vkCreateDescriptorSetLayout(device, &dsInfo, nullptr, p.setLayout.put(device)));
    const uint32_t count = p.pyramid ? 3u : 2u;
    const VkDescriptorPoolSize poolSize[] = {{storage, slots * count},
                                             {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, slots}};
    const VkDescriptorPoolCreateInfo poolInfo{
        VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, slots, p.pyramid ? 2u : 1u, poolSize};
    VK(vkCreateDescriptorPool(device, &poolInfo, nullptr, p.pool.put(device)));
    std::array<VkDescriptorSetLayout, slots> layouts;
    layouts.fill(p.setLayout);
    const VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, p.pool,
                                              slots, layouts.data()};
    VK(vkAllocateDescriptorSets(device, &setInfo, p.sets));
    for (uint32_t slot = 0; slot < slots; ++slot) {
        VkDescriptorBufferInfo buffers[3] = {{p.bounds.buffer, 0, boundsBytes},
                                             {p.commands[slot].buffer, 0, bufferBytes}};
        if (p.pyramid)
            buffers[2] = {p.pyramid->levels[slot].buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet writes[3]{};
        for (uint32_t i = 0; i < count; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = p.sets[slot];
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = storage;
            writes[i].pBufferInfo = &buffers[i];
        }
        vkUpdateDescriptorSets(device, count, writes, 0, nullptr);
    }

    const VkPushConstantRange range{stage, 0, sizeof(Frustum)};
    const VkPipelineLayoutCreateInfo layoutInfo{
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &p.setLayout.h, 1, &range};
    VK(vkCreatePipelineLayout(device, &layoutInfo, nullptr, p.layout.put(device)));
    auto create = [&](Pipeline &dst, std::span<const uint32_t> code, const char *entry) {
        Handle<VkShaderModule, vkDestroyShaderModule> shader;
        const VkShaderModuleCreateInfo shaderInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0,
                                                  code.size_bytes(), code.data()};
        VK(vkCreateShaderModule(device, &shaderInfo, nullptr, shader.put(device)));
        VkComputePipelineCreateInfo pipeline{};
        pipeline.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        pipeline.stage.module = shader;
        pipeline.stage.stage = stage;
        pipeline.stage.pName = entry;
        pipeline.layout = p.layout;
        VK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline, nullptr, dst.put(device)));
    };
    create(p.pipeline, spirv, "cull");
#if VERA_OPT_HIZ
    if (p.pyramid)
        create(p.pyramid->reduce, spv::reduceHiZ, "reduceHiZ");
#endif
}

Culler::~Culler() = default;
uint32_t Culler::clusters() const noexcept { return impl_->count; }
VkDeviceSize Culler::allocatedBytes() const noexcept { return impl_->total; }
bool Culler::compact() const noexcept { return impl_->compact; }
bool Culler::nearFirst() const noexcept { return impl_->ordered; }
bool Culler::split() const noexcept { return impl_->split; }
uint32_t Culler::solidClusters() const noexcept { return impl_->split ? impl_->solid : 0; }
bool Culler::hierarchical() const noexcept { return impl_->pyramid != nullptr; }

void Culler::record(VkCommandBuffer cmd, const glm::mat4 &vp, uint32_t slot, VkImageView depth) {
    require(cmd && slot < slots, "Invalid culling dispatch");
    const auto &p = *impl_;
    if (p.pyramid) {
        require(depth, "Hierarchical culling requires the current slot's depth view");
        VkDescriptorImageInfo image{VK_NULL_HANDLE, depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = p.sets[slot];
        write.dstBinding = 3;
        write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        write.descriptorCount = 1;
        write.pImageInfo = &image;
        vkUpdateDescriptorSets(p.pyramid->device, 1, &write, 0, nullptr);
    }
    dispatch(cmd, vp, slot, false);
}

void Culler::retest(VkCommandBuffer cmd, const glm::mat4 &vp, uint32_t slot) {
    require(cmd && slot < slots && hierarchical(), "Invalid culling retest");
    const auto &p = *impl_;
    const auto size = p.pyramid->extent;
    // Both passes use the slot's indirect stream. Complete the near draw
    // before resetting its count and writing the distant commands.
    barrier(cmd, p.commands[slot].buffer, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
            VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT,
            VK_PIPELINE_STAGE_2_CLEAR_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
            VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pyramid->reduce);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, 1, &p.sets[slot], 0, nullptr);
    vkCmdPushConstants(cmd, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(size), &size);
    vkCmdDispatch(cmd, (size.width + 31) / 32, (size.height + 31) / 32, 1);
    barrier(cmd, p.pyramid->levels[slot].buffer, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
            VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
            VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
    dispatch(cmd, vp, slot, true);
}

void Culler::dispatch(VkCommandBuffer cmd, const glm::mat4 &vp, uint32_t slot, bool late) {
    const auto &p = *impl_;
    const VkBuffer out = p.commands[slot].buffer;
    if (p.compact) {
        // The ordered scatter writes both counts after reading the histograms.
        if (p.ordered)
            vkCmdFillBuffer(cmd, out, p.commandBytes + countSize, histogramBytes, 0);
        else {
            vkCmdFillBuffer(cmd, out, 0, countSize, 0);
            vkCmdFillBuffer(cmd, out, p.commandBytes, countSize, 0);
        }
        barrier(cmd, out, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    }
    const glm::mat4 r = glm::transpose(vp);
    Frustum constants{{r[3] + r[0], r[3] - r[0], r[3] + r[1], r[3] - r[1], r[2], r[3] - r[2]},
                      p.count,
                      p.solid,
                      p.groupsX,
                      uint32_t(p.compact),
                      0,
                      p.primitiveStride,
                      {}};
    if (p.pyramid) {
        constants.reserved[0] = p.pyramid->extent.width | (late ? 0x80000000u : 0u);
        constants.reserved[1] = p.pyramid->extent.height;
    }
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, 1, &p.sets[slot], 0, nullptr);
    vkCmdPushConstants(cmd, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
    vkCmdDispatch(cmd, p.groupsX, p.groupsY, 1);
    if (p.ordered) {
        barrier(cmd, out, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
        constants.compact = 2; // scatter the ranked clusters into the original command layout
        vkCmdPushConstants(cmd, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
        vkCmdDispatch(cmd, p.groupsX, p.groupsY, 1);
    }
    // A completely culled frame can leave the compact count at the fill value.
    barrier(cmd, out, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
            VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
            VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
}

void Culler::draw(VkCommandBuffer cmd, uint32_t slot, Part part) const {
    require(cmd && slot < slots, "Invalid culling draw");
    const auto &p = *impl_;
    const VkBuffer out = p.commands[slot].buffer;
    // Without a classification every cluster belongs to the first range.
    const uint32_t begin = part == Part::masked ? p.solid : 0;
    const uint32_t end = part == Part::solid ? p.solid : p.count;
    if (p.compact) {
        if (begin < p.solid)
            vkCmdDrawIndexedIndirectCount(cmd, out, countSize, out, 0, p.solid, commandSize);
        if (end > p.solid)
            vkCmdDrawIndexedIndirectCount(cmd, out, countSize + VkDeviceSize(p.solid) * commandSize, out,
                                          p.commandBytes, p.count - p.solid, commandSize);
    } else {
        for (uint32_t first = begin; first < end;) {
            const uint32_t count = std::min(end - first, p.maxDraws);
            vkCmdDrawIndexedIndirect(cmd, out, countSize + VkDeviceSize(first) * commandSize, count,
                                     commandSize);
            first += count;
        }
    }
}

void Culler::copyCommands(VkCommandBuffer cmd, uint32_t slot, VkBuffer target) const {
    require(cmd && slot < slots && target, "Invalid culling readback");
    const VkBufferCopy copy{0, 0, impl_->commandBytes + (impl_->split ? countSize : 0)};
    vkCmdCopyBuffer(cmd, impl_->commands[slot].buffer, target, 1, &copy);
}
} // namespace vera
