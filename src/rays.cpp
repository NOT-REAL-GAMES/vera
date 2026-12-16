#include "rays.hpp"
#if VERA_OPT_CLAS || VERA_OPT_HITORDER
#include "cluster_data.hpp"
#include <numeric>
#include <cstdio>
#include <cstdlib>
#endif
#if VERA_OPT_OMM
#include "omm.hpp"
#include <cstdio>
#endif

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>
#include <vera/assets.hpp>

namespace vera {
namespace {

void check(VkResult result, const char *operation) {
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::string(operation) + " failed (" + std::to_string(result) + ")");
}

template <class Function> Function load(VkDevice device, const char *name) {
    auto fn = reinterpret_cast<Function>(vkGetDeviceProcAddr(device, name));
    if (!fn)
        throw std::runtime_error(std::string("Missing Vulkan entry point ") + name);
    return fn;
}

VkDeviceAddress address(VkDevice device, VkBuffer buffer) {
    VkBufferDeviceAddressInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    info.buffer = buffer;
    auto value = vkGetBufferDeviceAddress(device, &info);
    if (!value)
        throw std::runtime_error("Missing ray query buffer device address");
    return value;
}

// Own each allocation as soon as its first Vulkan call succeeds. A later
// failure while constructing the snapshot unwinds the partially built state.
struct Buffer {
    VkDevice device{};
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    VkDeviceAddress gpu{};
    VkDeviceSize bytes{};

    Buffer() = default;
    Buffer(const Buffer &) = delete;
    Buffer &operator=(const Buffer &) = delete;
    ~Buffer() { reset(); }
    void reset() noexcept {
        if (buffer)
            vkDestroyBuffer(device, buffer, nullptr);
        if (memory)
            vkFreeMemory(device, memory, nullptr);
        buffer = VK_NULL_HANDLE;
        memory = VK_NULL_HANDLE;
        gpu = bytes = 0;
    }

    void allocate(VkPhysicalDevice physical, VkDevice logical, VkDeviceSize size, VkBufferUsageFlags usage,
                  const void *source = nullptr, VkDeviceSize alignment = 1) {
        device = logical;
        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = size + alignment - 1;
        info.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkBuffer newBuffer{};
        check(vkCreateBuffer(device, &info, nullptr, &newBuffer), "vkCreateBuffer (ray query)");
        buffer = newBuffer;
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, buffer, &req);
        VkPhysicalDeviceMemoryProperties props{};
        vkGetPhysicalDeviceMemoryProperties(physical, &props);
        const auto required =
            source ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        std::uint32_t type = props.memoryTypeCount;
        for (std::uint32_t i = 0; i < props.memoryTypeCount; ++i) {
            if ((req.memoryTypeBits & (1u << i)) && (props.memoryTypes[i].propertyFlags & required)) {
                type = i;
                if (!source || (props.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
                    break;
            }
        }
        if (type == props.memoryTypeCount)
            throw std::runtime_error("No suitable ray query memory type");

        VkMemoryAllocateFlagsInfo flags{};
        flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
        flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        VkMemoryAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc.pNext = &flags;
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = type;
        VkDeviceMemory newDeviceMemory{};
        check(vkAllocateMemory(device, &alloc, nullptr, &newDeviceMemory), "vkAllocateMemory (ray query)");
        memory = newDeviceMemory;
        bytes = req.size;
        check(vkBindBufferMemory(device, buffer, memory, 0), "vkBindBufferMemory (ray query)");
        gpu = address(device, buffer);
        if (source) {
            const auto offset = (-gpu) & (alignment - 1);
            gpu += offset;
            void *dst{};
            check(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &dst), "vkMapMemory (ray input)");
            std::memcpy(static_cast<char *>(dst) + offset, source, size);
            VkMappedMemoryRange range{};
            range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
            range.memory = memory;
            range.size = VK_WHOLE_SIZE;
            const auto result = vkFlushMappedMemoryRanges(device, 1, &range);
            vkUnmapMemory(device, memory);
            check(result, "vkFlushMappedMemoryRanges (ray input)");
        }
    }
};

// Treat a material as solid only if every alpha sample must pass, even
// under bilinear filtering. Bound texture inspection per snapshot so a
// multi-gigabyte streamed portion never needs a second scan of every texel.
bool alwaysOpaque(const assets::Scene &scene, const assets::Material &m, std::size_t &budget) {
    using M = assets::Material;
    const auto &v = m.values;
    if (v[M::transmission_weight] != 0)
        return false;
    float cutoff = v[M::alpha_cutoff];
    if (v[M::geometry_opacity] < (cutoff >= 0 ? cutoff : 1.f))
        return false;
    if (cutoff == 0 || !v[M::texture_width] || !v[M::texture_height])
        return true;
    // Material texture bounds have already been checked during scene assembly.
    auto offset = std::size_t(v[M::texel_offset]);
    auto size = std::size_t(v[M::texture_width]) * std::size_t(v[M::texture_height]);
    if (size > budget || offset > scene.texels.size() || size > scene.texels.size() - offset)
        return false;
    budget -= size;
    auto pixels = scene.texels.data() + offset;
    return std::all_of(pixels, pixels + size, [](auto pixel) { return pixel >= 0xff000000u; });
}

std::vector<std::uint8_t> opacityTable(const assets::Scene &scene) {
    std::size_t budget = 1u << 20;
    std::vector<std::uint8_t> opaque;
    opaque.reserve(scene.materials.size());
    for (auto &m : scene.materials)
        opaque.push_back(alwaysOpaque(scene, m, budget));
    return opaque;
}

// A BLAS geometry has one opacity flag. Equal strides allow the shader to
// recover an index in the uploaded triangle list without a remap buffer.
// Only the last geometry may be short.
[[maybe_unused]] std::vector<std::uint8_t> classify(const assets::Scene &scene,
                                                    std::span<const std::uint32_t> indices,
                                                    std::uint32_t &stride, std::uint32_t maxRuns) {
    const auto opaque = opacityTable(scene);
    const auto count = indices.size() / 3;
    auto solid = [&](std::size_t i) { return opaque[scene.vertices[indices[3 * i]].material]; };
    if (maxRuns >= 2 && indices.data() != scene.indices.data()) {
        const auto first = solid(0);
        std::size_t split = 1;
        while (split < count && solid(split) == first)
            ++split;
        if (split == count)
            return {first};
        if (split >= count - split && split <= 0xffffffu) {
            auto end = split;
            while (end < count && solid(end) != first)
                ++end;
            if (end == count) {
                stride = std::uint32_t(split);
                return {first, std::uint8_t(!first)};
            }
        }
    }
    // Mixed runs keep the exact coverage test. This path also preserves the
    // existing primitive IDs that drive stochastic transmission and opacity.
    std::vector<std::uint8_t> runs;
    for (std::size_t i = 0; i < count; i += stride) {
        auto end = std::min(count, i + stride);
        auto j = i;
        while (j < end && solid(j))
            ++j;
        runs.push_back(j == end);
    }
    if (std::all_of(runs.begin(), runs.end(), [&](auto o) { return o == runs.front(); }))
        runs.resize(1);
    return runs;
}

#if VERA_OPT_OMM
// One shared four-state micromap for one contiguous cutout geometry. Special
// indices are unnecessary: every cutout references a dictionary entry. The
// BLAS usage count is the triangle count AFTER indirection, which may greatly
// exceed the number of unique entries used when building the micromap.
struct OpacityMap {
    Buffer inputs, storage;
    VkMicromapUsageEXT unique{}, references{};
    VkMicromapBuildInfoEXT build{VK_STRUCTURE_TYPE_MICROMAP_BUILD_INFO_EXT};
    VkAccelerationStructureTrianglesOpacityMicromapEXT attachment{
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_TRIANGLES_OPACITY_MICROMAP_EXT};
    PFN_vkCmdBuildMicromapsEXT record{};
    PFN_vkDestroyMicromapEXT destroy{};
    VkDeviceSize scratchSize{};

    ~OpacityMap() {
        if (attachment.micromap)
            destroy(storage.device, attachment.micromap, nullptr);
    }

    void prepare(VkPhysicalDevice physical, VkDevice device, const omm::Cooked &data) {
        if (data.data.empty())
            return;
        auto sizes = load<PFN_vkGetMicromapBuildSizesEXT>(device, "vkGetMicromapBuildSizesEXT");
        auto create = load<PFN_vkCreateMicromapEXT>(device, "vkCreateMicromapEXT");
        destroy = load<PFN_vkDestroyMicromapEXT>(device, "vkDestroyMicromapEXT");
        record = load<PFN_vkCmdBuildMicromapsEXT>(device, "vkCmdBuildMicromapsEXT");
        unique = {std::uint32_t(data.data.size() / omm::bytes), omm::level,
                  VK_OPACITY_MICROMAP_FORMAT_4_STATE_EXT};
        references = unique;
        references.count = std::uint32_t(data.indices.size());
        build.type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT;
        build.flags = VK_BUILD_MICROMAP_PREFER_FAST_TRACE_BIT_EXT;
        build.mode = VK_BUILD_MICROMAP_MODE_BUILD_EXT;
        build.usageCountsCount = 1;
        build.pUsageCounts = &unique;
        build.triangleArrayStride = sizeof(VkMicromapTriangleEXT);
        VkMicromapBuildSizesInfoEXT size{VK_STRUCTURE_TYPE_MICROMAP_BUILD_SIZES_INFO_EXT};
        sizes(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, &size);
        const size_t records = data.data.size();
        const size_t indices = records + unique.count * sizeof(VkMicromapTriangleEXT);
        const size_t bytes = indices + data.indices.size() * sizeof(std::uint32_t);
        static_assert(omm::bytes % 256 == 0);
        if (!size.micromapSize || size.micromapSize + size.buildScratchSize + bytes > (64u << 20))
            return;
        scratchSize = size.buildScratchSize;
        std::vector<std::uint8_t> upload(bytes);
        std::memcpy(upload.data(), data.data.data(), records);
        for (std::uint32_t i = 0; i < unique.count; ++i) {
            VkMicromapTriangleEXT desc{i * omm::bytes, omm::level, VK_OPACITY_MICROMAP_FORMAT_4_STATE_EXT};
            std::memcpy(upload.data() + records + i * sizeof(desc), &desc, sizeof(desc));
        }
        std::memcpy(upload.data() + indices, data.indices.data(), bytes - indices);
        inputs.allocate(physical, device, bytes,
                        VK_BUFFER_USAGE_MICROMAP_BUILD_INPUT_READ_ONLY_BIT_EXT |
                            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
                        upload.data(), 256);
        storage.allocate(physical, device, size.micromapSize, VK_BUFFER_USAGE_MICROMAP_STORAGE_BIT_EXT);
        VkMicromapCreateInfoEXT ci{VK_STRUCTURE_TYPE_MICROMAP_CREATE_INFO_EXT};
        ci.buffer = storage.buffer;
        ci.type = build.type;
        ci.size = size.micromapSize;
        VkMicromapEXT newMicromapEXT{};
        check(create(device, &ci, nullptr, &newMicromapEXT), "vkCreateMicromapEXT");
        attachment.micromap = newMicromapEXT;
        build.dstMicromap = attachment.micromap;
        build.data.deviceAddress = inputs.gpu;
        build.triangleArray.deviceAddress = inputs.gpu + records;
        attachment.indexType = VK_INDEX_TYPE_UINT32;
        attachment.indexStride = sizeof(std::uint32_t);
        attachment.indexBuffer.deviceAddress = inputs.gpu + indices;
        attachment.usageCountsCount = 1;
        attachment.pUsageCounts = &references;
    }
};
#endif

#if VERA_OPT_CLAS
struct OpacityMap;
#include "cluster_acceleration.inl"
#endif

struct Structure {
    Buffer storage;
    VkAccelerationStructureKHR handle{};
    PFN_vkDestroyAccelerationStructureKHR destroy{};
    VkAccelerationStructureGeometryKHR geometry{};
    VkAccelerationStructureBuildGeometryInfoKHR build{};
    std::vector<VkAccelerationStructureGeometryKHR> geometries;
    std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges;
    VkDeviceSize scratchSize{};

    ~Structure() { reset(); }
    void reset() noexcept {
        if (handle)
            destroy(storage.device, handle, nullptr);
        handle = VK_NULL_HANDLE;
        storage.reset();
    }

    void prepare(VkPhysicalDevice physical, VkDevice device, VkAccelerationStructureTypeKHR type,
                 std::uint32_t count, std::uint32_t stride = 0, const std::vector<std::uint8_t> &opaque = {},
                 const void *mask = nullptr, bool allowCompaction = false) {
        auto sizes = load<PFN_vkGetAccelerationStructureBuildSizesKHR>(
            device, "vkGetAccelerationStructureBuildSizesKHR");
        geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        auto n = std::max(1u, std::uint32_t(opaque.size()));
        geometries.assign(n, geometry);
        ranges.resize(n);
        std::vector<std::uint32_t> counts(n);
        for (auto i = 0u; i < n; ++i) {
            auto first = i * stride;
            counts[i] = ranges[i].primitiveCount = n == 1 ? count : std::min(stride, count - first);
            if (first)
                geometries[i].geometry.triangles.indexData.deviceAddress += VkDeviceSize(first) * 12;
            if (!opaque.empty() && opaque[i])
                geometries[i].flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
            else if (mask)
                geometries[i].geometry.triangles.pNext = mask;
        }
        build.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
        build.type = type;
        build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        if (allowCompaction)
            build.flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
        build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        build.geometryCount = n;
        build.pGeometries = geometries.data();
        VkAccelerationStructureBuildSizesInfoKHR result{};
        result.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
        sizes(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, counts.data(), &result);
        scratchSize = result.buildScratchSize;
        allocate(physical, device, type, result.accelerationStructureSize);
        build.dstAccelerationStructure = handle;
    }

    void prepareTop(VkPhysicalDevice physical, VkDevice device, Buffer &instances,
                    std::span<const VkAccelerationStructureInstanceKHR> records) {
        instances.allocate(physical, device, records.size_bytes(),
                           VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
                           records.data());
        geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        auto &data = geometry.geometry.instances;
        data.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        data.data.deviceAddress = instances.gpu;
        prepare(physical, device, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, uint32_t(records.size()));
    }

    void allocate(VkPhysicalDevice physical, VkDevice device, VkAccelerationStructureTypeKHR type,
                  VkDeviceSize size) {
        auto create = load<PFN_vkCreateAccelerationStructureKHR>(device, "vkCreateAccelerationStructureKHR");
        destroy = load<PFN_vkDestroyAccelerationStructureKHR>(device, "vkDestroyAccelerationStructureKHR");
        storage.allocate(physical, device, size, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR);
        VkAccelerationStructureCreateInfoKHR info{};
        info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
        info.buffer = storage.buffer;
        info.size = size;
        info.type = type;
        VkAccelerationStructureKHR newAccelerationStructureKHR{};
        check(create(device, &info, nullptr, &newAccelerationStructureKHR),
              "vkCreateAccelerationStructureKHR");
        handle = newAccelerationStructureKHR;
    }
};

void dependency(VkCommandBuffer cmd, VkPipelineStageFlags2 stages, VkAccessFlags2 accesses) {
    VkMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
    barrier.srcAccessMask =
        VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR | VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
    barrier.dstStageMask = stages;
    barrier.dstAccessMask = accesses;
    VkDependencyInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    info.memoryBarrierCount = 1;
    info.pMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(cmd, &info);
}
#if VERA_HAS_HITCOMPACT
#include "hit_compaction.inl"
#endif
} // namespace

std::vector<std::uint8_t> Rays::solidMaterials(const assets::Scene &scene) { return opacityTable(scene); }

std::vector<std::uint32_t> Rays::partition(const assets::Scene &scene) {
    using M = assets::Material;
    const auto count = scene.indices.size() / 3;
    if (!count || count > 2 * 0xffffffu)
        return {};
    auto opaque = opacityTable(scene);
    if (std::ranges::all_of(opaque, [](auto o) { return o != 0; }) ||
        std::ranges::none_of(opaque, [](auto o) { return o != 0; }))
        return {};
    for (std::size_t i = 0; i < opaque.size(); ++i) {
        const auto &v = scene.materials[i].values;
        if (!opaque[i] && (v[M::alpha_cutoff] < 0 || v[M::transmission_weight] != 0))
            return {};
    }
    // Touch the scattered vertex IDs just once. Scatter whole triangles in
    // source order within each class to keep spatially sorted clusters local.
    std::vector<std::uint8_t> classes(count);
    std::size_t solids = 0;
    for (std::size_t i = 0; i < count; ++i) {
        classes[i] = opaque[scene.vertices[scene.indices[i * 3]].material];
        solids += classes[i];
    }
    const auto masked = count - solids;
    if (!masked || !solids || std::max(masked, solids) > 0xffffffu)
        return {};
    std::size_t next[2] = {solids >= masked ? 3 * solids : 0, masked > solids ? 3 * masked : 0};
    std::vector<std::uint32_t> sorted(scene.indices.size());
    for (std::size_t i = 0; i < count; ++i) {
        auto &dst = next[classes[i]];
        std::copy_n(scene.indices.data() + 3 * i, 3, sorted.data() + dst);
        dst += 3;
    }
    return sorted;
}

struct Rays::Impl {
    PFN_vkCmdBuildAccelerationStructuresKHR build;
    Buffer instances, scratch;
#if VERA_OPT_OMM
    OpacityMap ommMap;
#endif
#if VERA_OPT_CLAS
    ClusterAcceleration clusters;
#endif
#if VERA_OPT_HITORDER
    Buffer cutoutIndices;
    std::vector<uint32_t> hitOrder;
#endif
    Structure bottom, top;
#if VERA_HAS_HITCOMPACT
    std::unique_ptr<HitCompaction> compact;
#endif
#if VERA_OPT_HITSPLIT
    Structure maskedBottom;
#endif
    bool recorded = false;

    Impl(VkPhysicalDevice physical, VkDevice device, VkBuffer vertices, std::uint32_t vertexCount,
         VkBuffer indices, std::uint32_t indexCount, const assets::Scene *scene,
         std::span<const std::uint32_t> uploadedIndices, [[maybe_unused]] bool opacityMicromap,
         [[maybe_unused]] MeshletProfile profile, [[maybe_unused]] std::span<const uint32_t> mapping) {
        if (!physical || !device || !vertices || !indices || vertexCount < 3 || indexCount < 3 ||
            indexCount % 3)
            throw std::invalid_argument("Expected non-empty indexed triangle buffers for ray queries");
        build = load<PFN_vkCmdBuildAccelerationStructuresKHR>(device, "vkCmdBuildAccelerationStructuresKHR");
        [[maybe_unused]] auto getAddress = load<PFN_vkGetAccelerationStructureDeviceAddressKHR>(
            device, "vkGetAccelerationStructureDeviceAddressKHR");
        VkPhysicalDeviceAccelerationStructurePropertiesKHR limits{};
        limits.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
        VkPhysicalDeviceProperties2 props{};
        props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        props.pNext = &limits;
#if VERA_OPT_OMM
        VkPhysicalDeviceOpacityMicromapPropertiesEXT ommCaps{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_PROPERTIES_EXT};
        if (opacityMicromap)
            limits.pNext = &ommCaps;
#endif
        vkGetPhysicalDeviceProperties2(physical, &props);
        if (indexCount / 3 > limits.maxPrimitiveCount)
            throw std::runtime_error("Ray query geometry exceeds maxPrimitiveCount");

        VkAccelerationStructureInstanceKHR records[2]{};
        auto &instance = records[0];
        uint32_t numInstances = 1;
#if !VERA_OPT_CLAS || VERA_OPT_CLASMIX
        bottom.geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        auto &triangles = bottom.geometry.geometry.triangles;
        triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        triangles.vertexData.deviceAddress = address(device, vertices);
        triangles.vertexStride = 36;
        triangles.maxVertex = vertexCount - 1;
        triangles.indexType = VK_INDEX_TYPE_UINT32;
        triangles.indexData.deviceAddress = address(device, indices);
#endif
#if VERA_OPT_CLAS
        if (!scene || scene->vertices.size() != vertexCount ||
            (uploadedIndices.empty() ? scene->indices.size() : uploadedIndices.size()) != indexCount)
            throw std::invalid_argument("CLAS needs the matching CPU scene");
        OpacityMap *micromaps = nullptr;
#if VERA_OPT_OMM
        if (opacityMicromap && ommCaps.maxOpacity4StateSubdivisionLevel >= omm::level)
            micromaps = &ommMap;
#endif
        clusters.prepare(physical, device, *scene, uploadedIndices, micromaps);
#if VERA_OPT_CLASMIX
        if (limits.maxInstanceCount < 2)
            throw std::runtime_error("Mixed clusters require two TLAS instances");
        bottom.prepare(physical, device, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
                       clusters.opaqueCount, 0, {1});
        numInstances = 2;
#else
        instance.accelerationStructureReference = clusters.blas;
#endif
#else
        // Bound build metadata even for millions of triangles. The 24-bit
        // instance custom index stores the number of triangles per geometry.
        const auto count = indexCount / 3;
        auto maxRuns = std::uint32_t(std::min<std::uint64_t>(limits.maxGeometryCount, 8192));
        auto stride = std::max(8u, 1u + (count - 1) / std::max(maxRuns, 1u));
        std::vector<std::uint8_t> opaque;
        if (scene && stride <= 0xffffffu) {
            if (uploadedIndices.empty())
                uploadedIndices = scene->indices;
            if (uploadedIndices.size() != indexCount || scene->vertices.size() != vertexCount)
                throw std::invalid_argument("CPU scene differs from ray query buffer counts");
            opaque = classify(*scene, uploadedIndices, stride, maxRuns);
        }
#if VERA_SHORT_CANDIDATE && !VERA_OPT_HITORDER
        if (opaque.size() != 2 || !opaque[0] || opaque[1])
            throw std::runtime_error("Direct alpha candidate addressing requires a solid prefix");
        std::fprintf(stderr, "Vera KHR direct candidates cutouts=%u\n", count - stride);
#endif
#if VERA_OPT_HITORDER
        // The hardware builder still sees ordinary indexed triangles. A
        // candidate's primitive index directly addresses meshlet-ordered UVs.
        std::vector<uint32_t> reordered;
        const bool solidFirst = scene && opaque.size() == 2 && opaque.front() && !opaque.back();
#if VERA_AUTO_MESHLETS
        if (profile != MeshletProfile::none && solidFirst)
#endif
        {
            if (!solidFirst || clusterCutoutStart(*scene, uploadedIndices) != stride)
                throw std::runtime_error("Hit order requires a solid prefix and a cutout suffix");
            auto suffix = uploadedIndices.subspan(3ull * stride);
            auto meshlets = makeClusters(*scene, suffix, 64, false);
            hitOrder.resize(count);
            std::iota(hitOrder.begin(), hitOrder.begin() + stride, 0u);
            reordered.resize(suffix.size());
            for (size_t i = 0; i < meshlets.source.size(); ++i) {
                hitOrder[stride + i] = stride + meshlets.source[i];
                std::copy_n(suffix.data() + 3ull * meshlets.source[i], 3, reordered.data() + i * 3);
            }
#if VERA_AUTO_MESHLETS
            if (std::getenv("VERA_TRACE_PROFILE"))
#endif
                std::fprintf(stderr, "Vera KHR meshlet hit order cap=64 clusters=%zu cutouts=%zu\n",
                             meshlets.ranges.size(), meshlets.source.size());
        }
#endif
        const void *mask = nullptr;
#if VERA_OPT_OMM
        if (opacityMicromap && ommCaps.maxOpacity4StateSubdivisionLevel >= omm::level && scene &&
            opaque.size() <= 2 && std::ranges::count(opaque, 0) == 1) {
            const auto first = opaque.front() ? stride : 0u;
            const auto masked = opaque.size() == 1 ? count : std::min(stride, count - first);
            auto faces = uploadedIndices.subspan(3 * first, 3 * masked);
#if VERA_OPT_HITORDER
            if (!reordered.empty())
                faces = reordered;
#endif
            ommMap.prepare(physical, device, omm::cook(*scene, faces));
            if (ommMap.attachment.micromap)
                mask = &ommMap.attachment;
        }
#endif
#if VERA_OPT_HITORDER
        if (!reordered.empty()) {
            // Keep CPU indices for meshlet construction and opacity cooking. The
            // BLAS reads the same first-use vertex permutation as rasterization.
            if (!mapping.empty()) {
                if (mapping.size() != vertexCount)
                    throw std::invalid_argument("Meshlet vertex mapping differs from vertex count");
                for (auto &index : reordered)
                    index = mapping[index];
            }
            cutoutIndices.allocate(physical, device, reordered.size() * sizeof(uint32_t),
                                   VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
                                   reordered.data());
        }
#endif
#if VERA_OPT_HITSPLIT
        // Isolate OMM storage and scratch to the short masked range. Each
        // instance has just one geometry, so both hit bases are constants.
        if (limits.maxInstanceCount < 2 || reordered.empty())
            throw std::runtime_error("Split BLAS requires two instances and ordered cutouts");
        maskedBottom.geometry = bottom.geometry;
        maskedBottom.geometry.geometry.triangles.indexData.deviceAddress = cutoutIndices.gpu;
        maskedBottom.prepare(physical, device, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
                             count - stride, 0, {0}, mask);
        bottom.prepare(physical, device, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, stride, 0, {1});
        numInstances = 2;
        std::fprintf(stderr, "Vera split KHR opaque=%u masked=%u\n", stride, count - stride);
#else
        bool compactBlas = false;
#if VERA_AUTO_MESHLETS
        if (!reordered.empty()) {
            const auto *option = std::getenv(profile == MeshletProfile::sparse ? "VERA_COMPACT_SPARSE_BLAS"
                                                                               : "VERA_COMPACT_NIGHT_BLAS");
            // Both meshlet profiles compact after the build ticket.
            // Keep the original layout available for diagnosis and low headroom.
            compactBlas = !option || std::strcmp(option, "0") != 0;
        }
#elif VERA_OPT_HITCOMPACT
        compactBlas = true;
#endif
        bottom.prepare(physical, device, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, count, stride,
                       opaque, mask, compactBlas);
#if VERA_OPT_HITORDER
        if (!reordered.empty())
            bottom.geometries[1].geometry.triangles.indexData.deviceAddress = cutoutIndices.gpu;
#endif
        instance.instanceCustomIndex = opaque.size() > 1 ? stride & 0xffffffu : 0u;
#endif
#endif
#if !VERA_OPT_CLAS || VERA_OPT_CLASMIX
        VkAccelerationStructureDeviceAddressInfoKHR addr{};
        addr.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
        addr.accelerationStructure = bottom.handle;
        instance.accelerationStructureReference = getAddress(device, &addr);
#endif
        instance.transform.matrix[0][0] = instance.transform.matrix[1][1] = instance.transform.matrix[2][2] =
            1;
        instance.mask = 0xff;
        instance.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        if (!instance.accelerationStructureReference)
            throw std::runtime_error("Invalid BLAS device address");
#if VERA_OPT_CLASMIX
        records[1] = instance;
        records[1].instanceCustomIndex = 1;
        records[1].accelerationStructureReference = clusters.blas;
#elif VERA_OPT_HITSPLIT
        records[1] = instance;
        records[1].instanceCustomIndex = stride & 0xffffffu;
        addr.accelerationStructure = maskedBottom.handle;
        records[1].accelerationStructureReference = getAddress(device, &addr);
        if (!records[1].accelerationStructureReference)
            throw std::runtime_error("Invalid masked BLAS device address");
#endif
        top.prepareTop(physical, device, instances, {records, numInstances});

        // Reuse the same aligned region for both builds, separated by a barrier.
        VkDeviceSize alignment = std::max(1u, limits.minAccelerationStructureScratchOffsetAlignment);
        VkDeviceSize size = std::max(bottom.scratchSize, top.scratchSize);
#if VERA_OPT_HITSPLIT
        size = std::max(size, maskedBottom.scratchSize);
#endif
#if VERA_OPT_CLAS
        alignment = std::max(alignment, clusters.scratchAlignment);
        size = std::max(size, clusters.scratchSize);
#endif
#if VERA_OPT_OMM
        size = std::max(size, ommMap.scratchSize);
#endif
#if VERA_HAS_HITCOMPACT
        if (compactBlas) {
            compact = std::make_unique<HitCompaction>();
            compact->init(physical, device, instance, alignment);
        }
#endif
        scratch.allocate(physical, device, std::max<VkDeviceSize>(size, 1) + alignment - 1,
                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        bottom.build.scratchData.deviceAddress = top.build.scratchData.deviceAddress =
            (scratch.gpu + alignment - 1) & ~(alignment - 1);
#if VERA_OPT_HITSPLIT
        maskedBottom.build.scratchData.deviceAddress = bottom.build.scratchData.deviceAddress;
#endif
#if VERA_OPT_OMM
        if (ommMap.attachment.micromap) {
            ommMap.build.scratchData.deviceAddress = bottom.build.scratchData.deviceAddress;
#if VERA_AUTO_NIGHT
            if (std::getenv("VERA_TRACE_PROFILE"))
#endif
                std::fprintf(stderr, "Vera OMM level=%u triangles=%u unique=%u input=%llu storage=%llu\n",
                             omm::level, ommMap.references.count, ommMap.unique.count,
                             static_cast<unsigned long long>(ommMap.inputs.bytes),
                             static_cast<unsigned long long>(ommMap.storage.bytes));
        }
#endif
    }
};

Rays::Rays(VkPhysicalDevice physical, VkDevice device, VkBuffer vertices, std::uint32_t vertexCount,
           VkBuffer indices, std::uint32_t indexCount, const assets::Scene *scene,
           std::span<const std::uint32_t> uploadedIndices, [[maybe_unused]] bool opacityMicromap,
           MeshletProfile profile, std::span<const std::uint32_t> mapping) {
    auto make = [&](bool enabled) {
        return std::make_unique<Impl>(physical, device, vertices, vertexCount, indices, indexCount, scene,
                                      uploadedIndices, enabled, profile, mapping);
    };
#if VERA_AUTO_MESHLETS
    if (profile != MeshletProfile::none) {
        // An incompatible cutout layout or a failed optional allocation must
        // leave both the original BLAS and its hit-record order available.
        try {
            impl_ = make(opacityMicromap);
            return;
        } catch (const std::runtime_error &e) {
            std::fprintf(stderr, "Vera meshlet profile fallback (%s)\n", e.what());
        } catch (const std::bad_alloc &) {
            std::fprintf(stderr, "Vera meshlet profile fallback (allocation)\n");
        }
        profile = MeshletProfile::none;
    }
#endif
#if VERA_OPT_OMM
    if (opacityMicromap) {
        // Build from scratch after unwinding the optional allocations. Even
        // a larger micromapped BLAS or scratch allocation may exceed memory.
        try {
            impl_ = make(true);
            return;
        } catch (const std::runtime_error &e) {
            std::fprintf(stderr, "Vera OMM fallback (%s)\n", e.what());
        } catch (const std::bad_alloc &) {
            std::fprintf(stderr, "Vera OMM fallback (allocation)\n");
        }
    }
#endif
    impl_ = make(false);
}
Rays::~Rays() = default;

void Rays::record(VkCommandBuffer commands, bool raygen) {
    if (!commands || impl_->recorded)
        throw std::logic_error("An acceleration snapshot requires one recording");
    const auto *top = impl_->top.ranges.data();
#if VERA_OPT_OMM
    auto &map = impl_->ommMap;
    if (map.attachment.micromap) {
        map.record(commands, 1, &map.build);
        // The BLAS reads the new object and reuses the same scratch range.
        VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_MICROMAP_BUILD_BIT_EXT;
        barrier.srcAccessMask = VK_ACCESS_2_MICROMAP_WRITE_BIT_EXT | VK_ACCESS_2_MICROMAP_READ_BIT_EXT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        barrier.dstAccessMask = VK_ACCESS_2_MICROMAP_READ_BIT_EXT |
                                VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                                VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        info.memoryBarrierCount = 1;
        info.pMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(commands, &info);
    }
#endif
#if VERA_OPT_CLAS
    impl_->clusters.record(commands, impl_->top.build.scratchData.deviceAddress);
#elif VERA_OPT_HITSPLIT
    const auto *masked = impl_->maskedBottom.ranges.data();
    impl_->build(commands, 1, &impl_->maskedBottom.build, &masked);
#endif
#if VERA_OPT_CLASMIX || VERA_OPT_HITSPLIT
    dependency(commands, VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
               VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                   VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
#endif
#if !VERA_OPT_CLAS || VERA_OPT_CLASMIX
    const auto *bottom = impl_->bottom.ranges.data();
    impl_->build(commands, 1, &impl_->bottom.build, &bottom);
#endif
    dependency(commands, VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
               VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                   VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
#if VERA_HAS_HITCOMPACT
    if (impl_->compact)
        impl_->compact->measure(commands, impl_->bottom.handle);
#endif
    impl_->build(commands, 1, &impl_->top.build, &top);
    dependency(commands,
               VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                   (raygen ? VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR : 0),
               VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
    impl_->recorded = true;
}

#if VERA_HAS_HITCOMPACT
void Rays::tryCompact(VkCommandBuffer cmd, uint32_t slot) {
    if (impl_->compact && impl_->recorded && !impl_->scratch.buffer)
        impl_->compact->record(cmd, slot, impl_->bottom, impl_->build);
}
#endif

void Rays::releaseBuildInputs([[maybe_unused]] uint32_t slot) noexcept {
#if VERA_HAS_HITCOMPACT
    if (impl_->compact && impl_->compact->pendingSlot == slot) {
        // The replacement TLAS has been traversed. All submissions referencing
        // the old pair and the compaction inputs have completed.
        impl_->compact->pendingSlot = UINT32_MAX;
        impl_->compact->instances.reset();
        impl_->compact->scratch.reset();
        impl_->top.reset();
        impl_->bottom.reset();
    }
#endif
    if (!impl_->recorded || !impl_->scratch.buffer)
        return;
    // Retain the AS objects and any shader-visible source map. The build
    // descriptors still contain device addresses, but can never be replayed.
    impl_->scratch.reset();
    impl_->instances.reset();
#if VERA_OPT_OMM
    impl_->ommMap.inputs.reset();
#endif
#if VERA_OPT_HITORDER
    impl_->cutoutIndices.reset();
#endif
#if VERA_OPT_CLAS
    auto &c = impl_->clusters;
    c.vertices.reset();
    c.indices.reset();
    c.staging.reset();
    for (auto *step : {&c.leaf, &c.root}) {
        step->params.reset();
        step->addresses.reset();
    }
#endif
}

VkAccelerationStructureKHR Rays::tlas() const {
#if VERA_HAS_HITCOMPACT
    if (impl_->compact && impl_->compact->top.handle)
        return impl_->compact->top.handle;
#endif
    return impl_->top.handle;
}
#if VERA_OPT_HITORDER
std::vector<uint32_t> Rays::takeClusterOrder() { return std::move(impl_->hitOrder); }
#elif VERA_OPT_CLASLOCAL
std::vector<uint32_t> Rays::takeClusterOrder() { return std::move(impl_->clusters.hitOrder); }
#endif
#if VERA_OPT_CLAS && (!VERA_OPT_CLASLOCAL || VERA_CLUSTER_AUDIT)
VkDescriptorBufferInfo Rays::sourceMap() const {
    return {impl_->clusters.source.buffer, 0, impl_->clusters.mapBytes};
}
#endif
VkDeviceSize Rays::allocatedBytes() const {
    VkDeviceSize bytes = impl_->bottom.storage.bytes + impl_->top.storage.bytes + impl_->scratch.bytes +
                         impl_->instances.bytes;
#if VERA_OPT_CLAS
    bytes += impl_->clusters.bytes();
#elif VERA_OPT_HITORDER
    bytes += impl_->cutoutIndices.bytes;
#if VERA_HAS_HITCOMPACT
    if (impl_->compact)
        bytes += impl_->compact->bytes();
#endif
#if VERA_OPT_HITSPLIT
    bytes += impl_->maskedBottom.storage.bytes;
#endif
#endif
#if VERA_OPT_OMM
    bytes += impl_->ommMap.inputs.bytes + impl_->ommMap.storage.bytes;
#endif
    return bytes;
}

} // namespace vera
