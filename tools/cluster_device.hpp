#pragma once
// Optional standalone measurement. No renderer state or Vulkan objects are shared.
#include "core.hpp"
#include "decodeCluster.hpp"

namespace {
using namespace vera;
using Addr = VkDeviceAddress;
constexpr auto asInput = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
constexpr auto asOutput = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR;
constexpr auto storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
constexpr auto prefer = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
struct Device : Context {
    VkPhysicalDeviceClusterAccelerationStructurePropertiesNV caps{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CLUSTER_ACCELERATION_STRUCTURE_PROPERTIES_NV};
    VkPhysicalDeviceAccelerationStructurePropertiesKHR ordinary{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    Handle<VkCommandPool, vkDestroyCommandPool> pool;
    VkCommandBuffer cmd{};
    Handle<VkQueryPool, vkDestroyQueryPool> timer;
    const unsigned samples;
    explicit Device(unsigned sampleCount) : samples(sampleCount) {
        owned = true;
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.apiVersion = VK_API_VERSION_1_4;
        VkInstanceCreateInfo ic{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ic.pApplicationInfo = &app;
        VK(vkCreateInstance(&ic, nullptr, &instance));
        uint32_t count = 0;
        VK(vkEnumeratePhysicalDevices(instance, &count, nullptr));
        std::vector<VkPhysicalDevice> devices(count);
        VK(vkEnumeratePhysicalDevices(instance, &count, devices.data()));
        VkPhysicalDeviceClusterAccelerationStructureFeaturesNV cluster{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CLUSTER_ACCELERATION_STRUCTURE_FEATURES_NV};
        VkPhysicalDeviceAccelerationStructureFeaturesKHR as{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, &cluster};
        VkPhysicalDeviceBufferDeviceAddressFeatures addr{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES, &as};
        VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &addr};
        for (auto gpu : devices) {
            vkGetPhysicalDeviceFeatures2(gpu, &f);
            if (cluster.clusterAccelerationStructure && as.accelerationStructure &&
                addr.bufferDeviceAddress) {
                physical = gpu;
                break;
            }
        }
        require(physical, "VK_NV_cluster_acceleration_structure unavailable");
        ordinary.pNext = &caps;
        VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &ordinary};
        vkGetPhysicalDeviceProperties2(physical, &properties);
        props = properties.properties;
        require(caps.maxTrianglesPerCluster >= 256 && caps.maxVerticesPerCluster >= 256, "cluster limits");
        vkGetPhysicalDeviceMemoryProperties(physical, &mem);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
        std::vector<VkQueueFamilyProperties> queues(count);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, queues.data());
        for (family = 0; family < count && !(queues[family].queueFlags & VK_QUEUE_COMPUTE_BIT); ++family) {
        }
        require(family < count, "no compute queue");
        float priority = 1;
        VkDeviceQueueCreateInfo qc{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qc.queueFamilyIndex = family;
        qc.queueCount = 1;
        qc.pQueuePriorities = &priority;
        const char *names[] = {VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
                               VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
                               VK_NV_CLUSTER_ACCELERATION_STRUCTURE_EXTENSION_NAME};
        addr = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES, &as, VK_TRUE};
        as = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, &cluster, VK_TRUE};
        VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &addr};
        dc.queueCreateInfoCount = 1;
        dc.pQueueCreateInfos = &qc;
        dc.enabledExtensionCount = std::size(names);
        dc.ppEnabledExtensionNames = names;
        VK(vkCreateDevice(physical, &dc, nullptr, &device));
        vkGetDeviceQueue(device, family, 0, &queue);
        if (samples) {
            timestampBits = queues[family].timestampValidBits;
            require(timestampBits > 0 && timestampBits <= 64, "no GPU timestamps on compute queue");
            VkQueryPoolCreateInfo tp{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            tp.queryType = VK_QUERY_TYPE_TIMESTAMP;
            tp.queryCount = 2;
            VK(vkCreateQueryPool(device, &tp, nullptr, timer.put(device)));
        }
        VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pc.queueFamilyIndex = family;
        VK(vkCreateCommandPool(device, &pc, nullptr, pool.put(device)));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = pool;
        ai.commandBufferCount = 1;
        VK(vkAllocateCommandBuffers(device, &ai, &cmd));
        std::cerr << props.deviceName << " driver=" << props.driverVersion
                  << " caps=" << caps.maxTrianglesPerCluster << '/' << caps.maxVerticesPerCluster << "\n";
    }
    // Time the isolated GPU operation. Keep the word-for-word memory
    // diagnostic available without timestamp queries or repeated submissions.
    template <class F> std::vector<double> measure(F record) {
        if (!samples) {
            submitAndWait(record);
            return {};
        }
        // The first large GPU task can start at desktop idle clocks after
        // CPU preprocessing. Use a time floor and warm up each stage in isolation.
        auto start = Timer::now();
        for (unsigned i = 0; i < 4 || elapsed(start) < 160.; ++i)
            submitAndWait(record);
        std::vector<double> result;
        result.reserve(samples);
        for (unsigned i = 0; i < samples; ++i) {
            submitAndWait([&](auto cmd) {
                vkCmdResetQueryPool(cmd, timer, 0, 2);
                vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timer, 0);
                record(cmd);
                vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timer, 1);
            });
            uint64_t times[2]{};
            VK(vkGetQueryPoolResults(device, timer, 0, 2, sizeof(times), times, sizeof(uint64_t),
                                     VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
            auto ticks = (times[1] - times[0]) & (UINT64_MAX >> (64 - timestampBits));
            require(ticks > 0, "missing GPU timestamp delta");
            result.push_back(double(ticks) * props.limits.timestampPeriod * 1e-6);
        }
        return result;
    }
    template <class F> void submitAndWait(F record) {
        VK(vkResetCommandPool(device, pool, 0));
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkBeginCommandBuffer(cmd, &bi));
        record(cmd);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0,
                             nullptr, 0, nullptr);
        VK(vkEndCommandBuffer(cmd));
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        VK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
        VK(vkQueueWaitIdle(queue));
    }
};
struct Buf : Buffer {
    Addr gpu{}, allocated{};
    Buf() = default;
    Buf(Device &c, size_t n, VkBufferUsageFlags flags, bool host = true, const void *data = nullptr,
        unsigned align = 1) {
        require(n > 0 && n < (1ull << 31) && align > 0 && (align == 1 || !data),
                "diagnostic allocation range");
        init(c, n + align - 1, flags | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, host, data);
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(c.device, buffer, &req);
        allocated = req.size;
        VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
        info.buffer = buffer;
        gpu = (vkGetBufferDeviceAddress(c.device, &info) + align - 1) & ~(Addr(align) - 1);
    }
};
std::vector<double> decode(Device &c, const Study &s, Buf &output) {
    Buf input(c, s.encoded.size(), storage, true, s.encoded.data());
    auto d = c.device;
    SetLayout set;
    VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT}};
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount = 2;
    sl.pBindings = bindings;
    VK(vkCreateDescriptorSetLayout(d, &sl, nullptr, set.put(d)));
    Layout layout;
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &set.h;
    VK(vkCreatePipelineLayout(d, &pl, nullptr, layout.put(d)));
    Pool descriptors;
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
    VkDescriptorPoolCreateInfo pc{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pc.maxSets = 1;
    pc.poolSizeCount = 1;
    pc.pPoolSizes = &ps;
    VK(vkCreateDescriptorPool(d, &pc, nullptr, descriptors.put(d)));
    VkDescriptorSet ds{};
    VkDescriptorSetAllocateInfo di{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    di.descriptorPool = descriptors;
    di.descriptorSetCount = 1;
    di.pSetLayouts = &set.h;
    VK(vkAllocateDescriptorSets(d, &di, &ds));
    for (unsigned i = 0; i < 2; ++i) {
        auto &buf = i ? output : input;
        VkDescriptorBufferInfo info{buf.buffer, 0, buf.size};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = ds;
        w.dstBinding = i;
        w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.descriptorCount = 1;
        w.pBufferInfo = &info;
        vkUpdateDescriptorSets(d, 1, &w, 0, nullptr);
    }
    Handle<VkShaderModule, vkDestroyShaderModule> module;
    VkShaderModuleCreateInfo mc{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mc.codeSize = sizeof(spv::decodeCluster);
    mc.pCode = spv::decodeCluster;
    VK(vkCreateShaderModule(d, &mc, nullptr, module.put(d)));
    Pipeline pipeline;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                nullptr,
                0,
                VK_SHADER_STAGE_COMPUTE_BIT,
                module,
                "decodeCluster"};
    ci.layout = layout;
    VK(vkCreateComputePipelines(d, VK_NULL_HANDLE, 1, &ci, nullptr, pipeline.put(d)));
    const auto groups = s.stats[0].clusters + s.stats[1].clusters;
    require(groups <= c.props.limits.maxComputeWorkGroupCount[0], "too many clusters");
    auto times = c.measure([&](auto cmd) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &ds, 0, nullptr);
        vkCmdDispatch(cmd, unsigned(groups), 1, 1);
    });
    return times;
}
void verifyDecode(Device &c, const Study &s, Buf &output) {
    // The CPU readback of millions of mapped device-local vertices can take
    // seconds and change GPU clocks. Keep validation outside the timed build
    // sequence and use a single transfer into cached host memory.
    Buffer host;
    host.init(c, output.size, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    c.submitAndWait([&](auto cmd) {
        VkBufferCopy copy{0, 0, output.size};
        vkCmdCopyBuffer(cmd, output.buffer, host.buffer, 1, &copy);
    });
    const auto *cursor = static_cast<const glm::vec3 *>(host.mapped);
    for (auto &batch : s.batches)
        for (auto &m : batch.clusters)
            for (auto i : batch.vertices(m))
                require(*cursor++ == s.decoded[i], "GPU grid decode mismatch");
}

// Current regular BLAS and a compacted-size query from an equivalent
// compaction-enabled build. Both use the same opaque/nonopaque partition.
struct Standard {
    std::vector<double> plainMs, buildMs, copyMs;
    VkDeviceSize reserved = 0, scratch = 0, compact = 0, allocated = 0;
    struct Acceleration {
        VkDevice device;
        PFN_vkDestroyAccelerationStructureKHR destroy;
        VkAccelerationStructureKHR handle{};
        ~Acceleration() {
            if (handle)
                destroy(device, handle, nullptr);
        }
    };
    Standard(Device &c, const Study &s) {
        auto d = c.device;
        std::vector<unsigned> indices;
        for (auto &b : s.batches)
            indices.insert(indices.end(), b.indices.begin(), b.indices.end());
        Buf vertices(c, 12 * s.points.size(), asInput, true, s.points.data());
        Buf ib(c, 4 * indices.size(), asInput, true, indices.data());
        VkAccelerationStructureGeometryKHR geos[2]{};
        unsigned counts[2]{};
        VkAccelerationStructureBuildRangeInfoKHR ranges[2]{};
        for (int i = 0; i < 2; ++i) {
            auto &g = geos[i];
            g.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
            g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
            g.flags = i ? 0 : VK_GEOMETRY_OPAQUE_BIT_KHR;
            auto &t = g.geometry.triangles;
            t.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
            t.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
            t.vertexData.deviceAddress = vertices.gpu;
            t.vertexStride = 12;
            t.maxVertex = unsigned(s.points.size() - 1);
            t.indexType = VK_INDEX_TYPE_UINT32;
            t.indexData.deviceAddress = ib.gpu + (i ? s.batches[0].indices.size() * 4 : 0);
            counts[i] = ranges[i].primitiveCount = unsigned(s.batches[i].indices.size() / 3);
            require(counts[i] > 0, "expected opaque and cutout geometry");
        }
        VkAccelerationStructureBuildGeometryInfoKHR build{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        build.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        build.flags = prefer;
        build.geometryCount = 2;
        build.pGeometries = geos;
        auto sizes =
            c.fn<PFN_vkGetAccelerationStructureBuildSizesKHR>("vkGetAccelerationStructureBuildSizesKHR");
        VkAccelerationStructureBuildSizesInfoKHR info{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        sizes(d, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, counts, &info);
        reserved = info.accelerationStructureSize;
        scratch = info.buildScratchSize;
        build.flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
        sizes(d, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, counts, &info);
        Buf object(c, info.accelerationStructureSize, asOutput, false);
        Buf tmp(c, std::max<Addr>(1, info.buildScratchSize), storage, false, nullptr,
                c.ordinary.minAccelerationStructureScratchOffsetAlignment);
        VkAccelerationStructureCreateInfoKHR ac{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        ac.buffer = object.buffer;
        ac.type = build.type;
        ac.size = object.size;
        auto create = c.fn<PFN_vkCreateAccelerationStructureKHR>("vkCreateAccelerationStructureKHR");
        auto destroy = c.fn<PFN_vkDestroyAccelerationStructureKHR>("vkDestroyAccelerationStructureKHR");
        auto record = c.fn<PFN_vkCmdBuildAccelerationStructuresKHR>("vkCmdBuildAccelerationStructuresKHR");
        auto query = c.fn<PFN_vkCmdWriteAccelerationStructuresPropertiesKHR>(
            "vkCmdWriteAccelerationStructuresPropertiesKHR");
        Handle<VkQueryPool, vkDestroyQueryPool> q;
        VkQueryPoolCreateInfo qp{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qp.queryCount = 1;
        qp.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
        VK(vkCreateQueryPool(d, &qp, nullptr, q.put(d)));
        Acceleration as{d, destroy};
        VK(create(d, &ac, nullptr, &as.handle));
        build.dstAccelerationStructure = as.handle;
        build.scratchData.deviceAddress = tmp.gpu;
        const auto *r = ranges;
        if (c.samples) {
            Buf source(c, reserved, asOutput, false);
            Buf scratchBuf(c, std::max<Addr>(1, scratch), storage, false, nullptr,
                           c.ordinary.minAccelerationStructureScratchOffsetAlignment);
            auto createInfo = ac;
            createInfo.buffer = source.buffer;
            createInfo.size = source.size;
            Acceleration standard{d, destroy};
            VK(create(d, &createInfo, nullptr, &standard.handle));
            auto plain = build;
            plain.dstAccelerationStructure = standard.handle;
            plain.scratchData.deviceAddress = scratchBuf.gpu;
            plain.flags = prefer;
            plainMs = c.measure([&](auto cmd) { record(cmd, 1, &plain, &r); });
        }
        buildMs = c.measure([&](auto cmd) {
            vkCmdResetQueryPool(cmd, q, 0, 1);
            record(cmd, 1, &build, &r);
            VkMemoryBarrier bar{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            bar.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
            bar.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                                 VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &bar, 0,
                                 nullptr, 0, nullptr);
            query(cmd, 1, &build.dstAccelerationStructure, qp.queryType, q, 0);
        });
        VK(vkGetQueryPoolResults(d, q, 0, 1, 8, &compact, 8,
                                 VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
        require(compact > 0 && compact <= object.size, "invalid compacted BLAS size");
        // Materialize the compacted reference so both paths account for the
        // allocation granularity actually returned by this device.
        Buf packed(c, compact, asOutput, false);
        allocated = packed.allocated;
        ac.buffer = packed.buffer;
        ac.size = compact;
        Acceleration target{d, destroy};
        VK(create(d, &ac, nullptr, &target.handle));
        auto copy = c.fn<PFN_vkCmdCopyAccelerationStructureKHR>("vkCmdCopyAccelerationStructureKHR");
        VkCopyAccelerationStructureInfoKHR cp{VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR};
        cp.src = as.handle;
        cp.dst = target.handle;
        cp.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
        copyMs = c.measure([&](auto cmd) { copy(cmd, &cp); });
    }
};

// Implicit placement returns the actual per-object addresses and lengths.
// Keep object storage alive for the next (cluster-to-BLAS) build.
struct ClusterBuild {
    std::vector<double> implicitMs, explicitMs;
    std::unique_ptr<Buf> objects, addresses;
    Addr reserved = 0, scratch = 0, raw = 0, span = 0;
    template <class T>
    ClusterBuild(Device &c, VkClusterAccelerationStructureInputInfoNV in, const std::vector<T> &records,
                 unsigned alignment) {
        unsigned n = unsigned(records.size());
        in.maxAccelerationStructureCount = n;
        in.flags = prefer;
        in.opMode = VK_CLUSTER_ACCELERATION_STRUCTURE_OP_MODE_IMPLICIT_DESTINATIONS_NV;
        VkAccelerationStructureBuildSizesInfoKHR size{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        auto sizes = c.fn<PFN_vkGetClusterAccelerationStructureBuildSizesNV>(
            "vkGetClusterAccelerationStructureBuildSizesNV");
        sizes(c.device, &in, &size);
        reserved = size.accelerationStructureSize;
        scratch = size.buildScratchSize;
        Buf params(c, records.size() * sizeof(T), asInput, true, records.data());
        Buf temp(c, std::max<Addr>(1, scratch), storage, false, nullptr, c.caps.clusterScratchByteAlignment);
        objects = std::make_unique<Buf>(c, reserved, asOutput | storage, false, nullptr, alignment);
        addresses = std::make_unique<Buf>(c, n * 8, asOutput | asInput | storage);
        Buf lengths(c, n * 8, asOutput | asInput | storage);
        std::memset(lengths.mapped, 0, n * 8);
        VkClusterAccelerationStructureCommandsInfoNV op{
            VK_STRUCTURE_TYPE_CLUSTER_ACCELERATION_STRUCTURE_COMMANDS_INFO_NV};
        op.input = in;
        op.dstImplicitData = objects->gpu;
        op.scratchData = temp.gpu;
        op.dstAddressesArray = {addresses->gpu, 8, n * 8};
        op.dstSizesArray = {lengths.gpu, 8, n * 8};
        op.srcInfosArray = {params.gpu, sizeof(T), params.size};
        auto record = c.fn<PFN_vkCmdBuildClusterAccelerationStructureIndirectNV>(
            "vkCmdBuildClusterAccelerationStructureIndirectNV");
        implicitMs = c.measure([&](auto cmd) { record(cmd, &op); });
        auto p = static_cast<Addr *>(addresses->mapped);
        auto l = static_cast<const Addr *>(lengths.mapped);
        std::vector<std::pair<Addr, Addr>> ranges;
        for (unsigned i = 0; i < n; ++i) {
            require(l[i] > 0 && l[i] <= reserved && p[i] >= objects->gpu &&
                        p[i] <= objects->gpu + reserved - l[i] && p[i] % alignment == 0,
                    "invalid CLAS output range");
            raw += l[i];
            span = std::max(span, p[i] - objects->gpu + l[i]);
            ranges.emplace_back(p[i], p[i] + l[i]);
        }
        std::sort(ranges.begin(), ranges.end());
        for (size_t i = 1; i < ranges.size(); ++i)
            require(ranges[i - 1].second <= ranges[i].first, "overlapping clusters");
        // Build again with explicit addresses to measure a right-sized
        // allocation including object alignment, without retaining scratch.
        Addr total = 0;
        for (unsigned i = 0; i < n; ++i) {
            p[i] = total;
            total += (l[i] + alignment - 1) & ~(Addr(alignment) - 1);
        }
        require(total <= reserved + alignment, "cluster layout exceeds reserved bytes");
        objects.reset();
        objects = std::make_unique<Buf>(c, total, asOutput | storage, false, nullptr, alignment);
        for (unsigned i = 0; i < n; ++i)
            p[i] += objects->gpu;
        op.input.opMode = VK_CLUSTER_ACCELERATION_STRUCTURE_OP_MODE_EXPLICIT_DESTINATIONS_NV;
        op.dstImplicitData = 0;
        sizes(c.device, &op.input, &size);
        Buf explicitScratch(c, std::max<Addr>(1, size.buildScratchSize), storage, false, nullptr,
                            c.caps.clusterScratchByteAlignment);
        op.scratchData = explicitScratch.gpu;
        explicitMs = c.measure([&](auto cmd) { record(cmd, &op); });
    }
};

void runDevice(const Study &s, unsigned cap, const CookTime &cpu, unsigned samples, bool reverse) {
    Device d(samples);
    Standard blas(d, s);
    size_t n = s.stats[0].copies + s.stats[1].copies;
    size_t triangles = s.stats[0].faces + s.stats[1].faces;
    Buf verts(d, n * 12, asInput | storage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    Buf idx(d, 3 * triangles, asInput);
    // Address this array with (clusterID + localPrimitive), allowing one
    // uint32 per triangle and no second table for cluster offsets.
    Buf idMap(d, 4 * triangles, storage);
    size_t first = 0;
    for (const auto &batch : s.batches) {
        std::memcpy(static_cast<unsigned *>(idMap.mapped) + first, batch.remap.data(),
                    batch.remap.size() * 4);
        first += batch.remap.size();
    }
    std::vector<VkClusterAccelerationStructureBuildTriangleClusterInfoNV> ranges;
    size_t vbase = 0, ibase = 0;
    for (unsigned i = 0; i < 2; ++i) {
        auto &batch = s.batches[i];
        for (auto &m : batch.clusters) {
            auto &r = ranges.emplace_back();
            r.clusterID = unsigned(ibase / 3);
            r.triangleCount = m.triangle_count;
            r.vertexCount = m.vertex_count;
            r.indexType = r.opacityMicromapIndexType = VK_CLUSTER_ACCELERATION_STRUCTURE_INDEX_FORMAT_8BIT_NV;
            r.vertexBufferStride = 12;
            r.baseGeometryIndexAndGeometryFlags.geometryIndex = i;
            r.baseGeometryIndexAndGeometryFlags.geometryFlags =
                i ? 0 : VK_CLUSTER_ACCELERATION_STRUCTURE_GEOMETRY_OPAQUE_BIT_NV;
            r.vertexBuffer = verts.gpu + vbase * 12;
            r.indexBuffer = idx.gpu + ibase;
            std::memcpy(static_cast<char *>(idx.mapped) + ibase, batch.micro.data() + m.triangle_offset,
                        3 * m.triangle_count);
            for (auto j : batch.vertices(m))
                static_cast<glm::vec3 *>(verts.mapped)[vbase++] = s.points[j];
            ibase += 3 * m.triangle_count;
        }
    }
    require(vbase == n && ibase == idx.size, "incomplete build data");
    if (samples && cap == (reverse ? 256u : 128u))
        std::cout << "max_triangles,input,sample,cpu_preprocess_ms,cpu_spatial_ms,cpu_remap_ms,cpu_quantize_"
                     "ms,cpu_pack_verify_ms,"
                     "gpu_plain_ms,gpu_compactable_ms,gpu_compact_copy_ms,gpu_decode_ms,gpu_clas_implicit_ms,"
                     "gpu_clas_explicit_ms,"
                     "gpu_bottom_implicit_ms,gpu_bottom_explicit_ms,blas_compact_bytes,cluster_bytes,id_map_"
                     "bytes\n";
    if (!samples && cap == 128)
        std::cout << "max_triangles,input,clusters,vertices,packed_vertex_bytes,blas_reserved,blas_scratch,"
                     "blas_compact,clas_reserved,clas_scratch,clas_used,clas_span,bottom_reserved,bottom_"
                     "scratch,bottom_used,bottom_span,id_map_bytes,clas_allocated,bottom_allocated,id_map_"
                     "allocated,blas_compact_allocated\n";
    for (bool grid : {reverse, !reverse}) {
        std::vector<double> decodeMs(samples);
        if (grid)
            decodeMs = decode(d, s, verts);
        else if (reverse) {
            auto *vertex = static_cast<glm::vec3 *>(verts.mapped);
            for (const auto &batch : s.batches)
                for (const auto &m : batch.clusters)
                    for (auto i : batch.vertices(m))
                        *vertex++ = s.points[i];
        }
        VkClusterAccelerationStructureTriangleClusterInputNV tri{
            VK_STRUCTURE_TYPE_CLUSTER_ACCELERATION_STRUCTURE_TRIANGLE_CLUSTER_INPUT_NV};
        tri.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        tri.maxGeometryIndexValue = 1;
        tri.maxClusterUniqueGeometryCount = 1;
        tri.maxClusterTriangleCount = cap;
        tri.maxClusterVertexCount = 256;
        tri.maxTotalTriangleCount = unsigned(triangles);
        tri.maxTotalVertexCount = unsigned(n);
        VkClusterAccelerationStructureInputInfoNV in{
            VK_STRUCTURE_TYPE_CLUSTER_ACCELERATION_STRUCTURE_INPUT_INFO_NV};
        in.opType = VK_CLUSTER_ACCELERATION_STRUCTURE_OP_TYPE_BUILD_TRIANGLE_CLUSTER_NV;
        in.opInput.pTriangleClusters = &tri;
        ClusterBuild clusters(d, in, ranges, d.caps.clusterByteAlignment);
        VkClusterAccelerationStructureClustersBottomLevelInputNV tree{
            VK_STRUCTURE_TYPE_CLUSTER_ACCELERATION_STRUCTURE_CLUSTERS_BOTTOM_LEVEL_INPUT_NV};
        tree.maxTotalClusterCount = tree.maxClusterCountPerAccelerationStructure = unsigned(ranges.size());
        in.opType = VK_CLUSTER_ACCELERATION_STRUCTURE_OP_TYPE_BUILD_CLUSTERS_BOTTOM_LEVEL_NV;
        in.opInput.pClustersBottomLevel = &tree;
        std::vector<VkClusterAccelerationStructureBuildClustersBottomLevelInfoNV> roots{
            {unsigned(ranges.size()), 8, clusters.addresses->gpu}};
        ClusterBuild bottom(d, in, roots, d.caps.clusterBottomLevelByteAlignment);
        if (grid)
            verifyDecode(d, s, verts);
        if (samples) {
            // Both variants for this cap share one KHR reference and CPU
            // preprocessing run. Report raw component samples for analysis.
            for (unsigned i = 0; i < samples; ++i) {
                std::cout << cap << ',' << (grid ? "grid14" : "float") << ',' << i << ',' << cpu.preprocess
                          << ',' << cpu.spatial << ',' << cpu.remap << ',' << (grid ? cpu.quantize : 0) << ','
                          << (grid ? cpu.verify : 0) << ',' << blas.plainMs[i] << ',' << blas.buildMs[i]
                          << ',' << blas.copyMs[i] << ',' << decodeMs[i] << ',' << clusters.implicitMs[i]
                          << ',' << clusters.explicitMs[i] << ',' << bottom.implicitMs[i] << ','
                          << bottom.explicitMs[i] << ',' << blas.allocated << ','
                          << clusters.objects->allocated + bottom.objects->allocated << ',' << idMap.allocated
                          << '\n';
            }
            std::cout.flush();
            continue;
        }
        std::cout << cap << ',' << (grid ? "grid14" : "float") << ',' << ranges.size() << ',' << n << ','
                  << (grid ? s.encoded.size() : n * 12) << ',' << blas.reserved << ',' << blas.scratch << ','
                  << blas.compact << ',' << clusters.reserved << ',' << clusters.scratch << ','
                  << clusters.raw << ',' << clusters.span << ',' << bottom.reserved << ',' << bottom.scratch
                  << ',' << bottom.raw << ',' << bottom.span << ',' << triangles * 4 << ','
                  << clusters.objects->allocated << ',' << bottom.objects->allocated << ',' << idMap.allocated
                  << ',' << blas.allocated << std::endl;
    }
}
} // namespace
