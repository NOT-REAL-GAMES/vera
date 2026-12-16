// Included inside rays.cpp's private namespace for the opt-in NV cluster benchmark.
// The two builds and their consumer TLAS are recorded together, with no readback.
struct ClusterAcceleration {
    static constexpr auto input = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    static constexpr auto output =
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    PFN_vkCmdBuildClusterAccelerationStructureIndirectNV build{};
    VkClusterAccelerationStructureTriangleClusterInputNV tri{
        VK_STRUCTURE_TYPE_CLUSTER_ACCELERATION_STRUCTURE_TRIANGLE_CLUSTER_INPUT_NV};
    VkClusterAccelerationStructureClustersBottomLevelInputNV tree{
        VK_STRUCTURE_TYPE_CLUSTER_ACCELERATION_STRUCTURE_CLUSTERS_BOTTOM_LEVEL_INPUT_NV};
    VkDeviceSize scratchSize{}, scratchAlignment{}, mapBytes{};
    Buffer vertices, indices, source, staging;
#if VERA_OPT_CLASLOCAL
    std::vector<uint32_t> hitOrder;
#endif

    struct Step {
        Buffer params, addresses, objects;
        VkClusterAccelerationStructureCommandsInfoNV op{
            VK_STRUCTURE_TYPE_CLUSTER_ACCELERATION_STRUCTURE_COMMANDS_INFO_NV};
        VkDeviceSize bytes() const { return params.bytes + addresses.bytes + objects.bytes; }
    } leaf, root;

    void prepare(VkPhysicalDevice physical, VkDevice device, const assets::Scene &scene,
                 std::span<const uint32_t> ordered, [[maybe_unused]] OpacityMap *micromaps) {
        const char *limit = std::getenv("VERA_CLUSTER_CAP"), *grid = std::getenv("VERA_CLUSTER_GRID");
        const unsigned cap = !limit || !std::strcmp(limit, "256") ? 256
                             : !std::strcmp(limit, "128")         ? 128
                             : !std::strcmp(limit, "64")          ? 64
                             : !std::strcmp(limit, "32")          ? 32
                                                                  : 0;
        if (!cap || (grid && std::strcmp(grid, "0") && std::strcmp(grid, "1")))
            throw std::invalid_argument("Expected VERA_CLUSTER_CAP=32/64/128/256 and VERA_CLUSTER_GRID=0/1");
        const unsigned vertexCap = cap <= 64 ? cap : 256;
        const bool quantized = grid && *grid == '1';
        VkPhysicalDeviceClusterAccelerationStructurePropertiesNV caps{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CLUSTER_ACCELERATION_STRUCTURE_PROPERTIES_NV};
        VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &caps};
        vkGetPhysicalDeviceProperties2(physical, &props);
        if (caps.maxTrianglesPerCluster < cap || caps.maxVerticesPerCluster < vertexCap ||
            caps.maxClusterGeometryIndex < 1)
            throw std::runtime_error("Insufficient cluster limits");
        scratchAlignment = caps.clusterScratchByteAlignment;
        build = load<PFN_vkCmdBuildClusterAccelerationStructureIndirectNV>(
            device, "vkCmdBuildClusterAccelerationStructureIndirectNV");
        auto sizes = load<PFN_vkGetClusterAccelerationStructureBuildSizesNV>(
            device, "vkGetClusterAccelerationStructureBuildSizesNV");
        uint32_t primitiveBase = 0;
        std::span<const uint32_t> exact;
#if VERA_OPT_CLASMIX
        if (ordered.empty())
            ordered = scene.indices;
        primitiveBase = clusterCutoutStart(scene, ordered);
        exact = ordered.first(3ull * primitiveBase);
        ordered = ordered.subspan(exact.size());
#endif
        auto data = makeClusters(scene, ordered, cap, quantized, exact);
#if VERA_OPT_OMM
        // The cluster stream groups cutouts after solids. Cook the same
        // conservative UV dictionary in that order, preserving every corner.
        uint32_t firstMasked = 0;
        for (auto range : data.ranges) {
            if (!range.opaque)
                break;
            firstMasked += range.triangles;
        }
        if (micromaps && firstMasked < data.source.size()) {
            if (ordered.empty())
                ordered = scene.indices;
            std::vector<uint32_t> masked(3 * (data.source.size() - firstMasked));
            for (size_t i = firstMasked; i < data.source.size(); ++i)
                std::copy_n(ordered.data() + 3ull * data.source[i], 3, masked.data() + 3 * (i - firstMasked));
            micromaps->prepare(physical, device, omm::cook(scene, masked));
        }
        bool useMicromaps = micromaps && micromaps->attachment.micromap;
#endif
#if VERA_OPT_CLASMIX
        // Only the masked suffix changes order. Opaque IDs remain untouched.
        for (auto &id : data.source)
            id += primitiveBase;
        data.source.insert(data.source.begin(), primitiveBase, 0);
        std::iota(data.source.begin(), data.source.begin() + primitiveBase, 0u);
#endif
#if !VERA_OPT_CLASLOCAL || VERA_CLUSTER_AUDIT
        mapBytes = data.source.size() * sizeof(uint32_t);
        if (mapBytes > props.properties.limits.maxStorageBufferRange)
            throw std::runtime_error("CLAS source map exceeds storage buffer range");
        // Only the source map is accessed at trace time. Stage it into device-local memory.
        staging.allocate(physical, device, mapBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, data.source.data());
        source.allocate(physical, device, mapBytes,
                        VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
#endif
#if VERA_OPT_CLASLOCAL
        hitOrder = std::move(data.source);
#endif
        vertices.allocate(physical, device, data.xyz.size() * sizeof(float), input, data.xyz.data());
        indices.allocate(physical, device, data.indices.size(), input, data.indices.data());

        std::vector<VkClusterAccelerationStructureBuildTriangleClusterInfoNV> records;
        records.reserve(data.ranges.size());
        uint32_t v = 0, t = 0;
        for (auto range : data.ranges) {
            auto &r = records.emplace_back();
            r.clusterID = primitiveBase + t;
#if VERA_OPT_CLASFAST
            // Mixed mode always has a nonempty ordinary prefix. Decoding with
            // +1 also maps the hardware's non-cluster ID (UINT32_MAX) to zero.
            --r.clusterID;
#endif
            r.triangleCount = range.triangles;
            r.vertexCount = range.vertices;
            r.indexType = r.opacityMicromapIndexType = VK_CLUSTER_ACCELERATION_STRUCTURE_INDEX_FORMAT_8BIT_NV;
#if VERA_OPT_OMM
            if (useMicromaps && !range.opaque) {
                r.opacityMicromapArray = micromaps->storage.gpu;
                r.opacityMicromapIndexType = VK_CLUSTER_ACCELERATION_STRUCTURE_INDEX_FORMAT_32BIT_NV;
                r.opacityMicromapIndexBuffer =
                    micromaps->attachment.indexBuffer.deviceAddress + 4ull * (t - firstMasked);
                r.opacityMicromapIndexBufferStride = 4;
            }
#endif
            r.vertexBufferStride = 12;
            r.baseGeometryIndexAndGeometryFlags.geometryIndex = range.opaque ? 0 : 1;
            r.baseGeometryIndexAndGeometryFlags.geometryFlags =
                range.opaque ? VK_CLUSTER_ACCELERATION_STRUCTURE_GEOMETRY_OPAQUE_BIT_NV : 0;
            r.vertexBuffer = vertices.gpu + 12ull * v;
            r.indexBuffer = indices.gpu + 3ull * t;
            v += range.vertices;
            t += range.triangles;
        }
        const uint32_t count = uint32_t(records.size());
        tri.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        tri.maxGeometryIndexValue = 1;
        tri.maxClusterUniqueGeometryCount = 1;
        tri.maxClusterTriangleCount = cap;
        tri.maxClusterVertexCount = vertexCap;
        tri.maxTotalTriangleCount = t;
        tri.maxTotalVertexCount = v;
        tree.maxTotalClusterCount = tree.maxClusterCountPerAccelerationStructure = count;
        leaf.op.input.opType = VK_CLUSTER_ACCELERATION_STRUCTURE_OP_TYPE_BUILD_TRIANGLE_CLUSTER_NV;
        leaf.op.input.opInput.pTriangleClusters = &tri;
        root.op.input.opType = VK_CLUSTER_ACCELERATION_STRUCTURE_OP_TYPE_BUILD_CLUSTERS_BOTTOM_LEVEL_NV;
        root.op.input.opInput.pClustersBottomLevel = &tree;
        auto setup = [&](Step &step, const auto *infos, uint32_t n, VkDeviceSize alignment) {
            auto &op = step.op;
            op.input.sType = VK_STRUCTURE_TYPE_CLUSTER_ACCELERATION_STRUCTURE_INPUT_INFO_NV;
            op.input.maxAccelerationStructureCount = n;
            op.input.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
#if VERA_OPT_OMM
            if (useMicromaps && &step == &leaf)
                op.input.flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_CLUSTER_OPACITY_MICROMAPS_BIT_NV;
#endif
            op.input.opMode = VK_CLUSTER_ACCELERATION_STRUCTURE_OP_MODE_IMPLICIT_DESTINATIONS_NV;
            VkAccelerationStructureBuildSizesInfoKHR size{
                VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
            sizes(device, &op.input, &size);
            step.objects.allocate(physical, device, size.accelerationStructureSize, output, nullptr,
                                  alignment);
            auto address = (step.objects.gpu + alignment - 1) & ~(alignment - 1);
            if (&step == &root) {
                // The TLAS instance needs the BLAS address before submission.
                op.input.opMode = VK_CLUSTER_ACCELERATION_STRUCTURE_OP_MODE_EXPLICIT_DESTINATIONS_NV;
                sizes(device, &op.input, &size);
                step.addresses.allocate(physical, device, 8, input | output, &address);
            } else {
                op.dstImplicitData = address;
                step.addresses.allocate(physical, device, 8ull * n, input | output);
            }
            scratchSize = std::max(scratchSize, size.buildScratchSize);
            step.params.allocate(physical, device, n * sizeof(*infos), input, infos);
            op.srcInfosArray = {step.params.gpu, sizeof(*infos), n * sizeof(*infos)};
            op.dstAddressesArray = {step.addresses.gpu, 8, 8ull * n};
            return address;
        };
        setup(leaf, records.data(), count, caps.clusterByteAlignment);
        VkClusterAccelerationStructureBuildClustersBottomLevelInfoNV info{count, 8, leaf.addresses.gpu};
        blas = setup(root, &info, 1, caps.clusterBottomLevelByteAlignment);
        if (primitiveBase)
            std::fprintf(stderr, "Vera mixed KHR opaque=%u CLAS masked=%u\n", primitiveBase, t);
        opaqueCount = primitiveBase;
        std::fprintf(stderr, "Vera CLAS cap=%u grid=%d clusters=%u triangles=%u reserved=%llu map=%llu\n",
                     cap, int(quantized), count, t,
                     static_cast<unsigned long long>(leaf.objects.bytes + root.objects.bytes),
                     static_cast<unsigned long long>(mapBytes));
    }
    uint32_t opaqueCount{};
    VkDeviceAddress blas{};
    void record(VkCommandBuffer cmd, VkDeviceAddress scratch) {
        if (mapBytes) {
            VkBufferCopy copy{0, 0, mapBytes};
            vkCmdCopyBuffer(cmd, staging.buffer, source.buffer, 1, &copy);
        }
        leaf.op.scratchData = root.op.scratchData = scratch;
        build(cmd, &leaf.op);
        // Order the address array, cluster data and reuse of the same scratch space.
        VkMemoryBarrier2 bar{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        bar.srcStageMask =
            VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_2_COPY_BIT;
        bar.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        bar.dstStageMask =
            VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        bar.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.memoryBarrierCount = 1;
        dep.pMemoryBarriers = &bar;
        vkCmdPipelineBarrier2(cmd, &dep);
        build(cmd, &root.op);
    }
    VkDeviceSize bytes() const {
        return vertices.bytes + indices.bytes + staging.bytes + source.bytes + leaf.bytes() + root.bytes();
    }
};
