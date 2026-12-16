// Included in rays.cpp for the single-BLAS meshlet profile. The first
// submission renders normally. A later frame can copy the measured BLAS
// and build its own TLAS without modifying descriptors of frames in flight.
struct HitCompaction {
    PFN_vkCmdCopyAccelerationStructureKHR copy{};
    VkDevice device{};
    VkPhysicalDevice physical{};
    VkDeviceSize alignment{};
    VkAccelerationStructureInstanceKHR instance{};
    VkQueryPool query{};
    uint32_t pendingSlot = UINT32_MAX;
    Buffer instances, scratch;
    Structure bottom, top;

    ~HitCompaction() {
        if (query)
            vkDestroyQueryPool(device, query, nullptr);
    }
    VkDeviceSize bytes() const {
        return bottom.storage.bytes + top.storage.bytes + scratch.bytes + instances.bytes;
    }
    void init(VkPhysicalDevice gpu, VkDevice logical, const VkAccelerationStructureInstanceKHR &source,
              VkDeviceSize align) {
        device = logical;
        copy = load<PFN_vkCmdCopyAccelerationStructureKHR>(device, "vkCmdCopyAccelerationStructureKHR");
        physical = gpu;
        alignment = align;
        instance = source;
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
        info.queryCount = 1;
        VkQueryPool newQueryPool{};
        check(vkCreateQueryPool(device, &info, nullptr, &newQueryPool), "create BLAS size query");
        query = newQueryPool;
    }
    void measure(VkCommandBuffer cmd, VkAccelerationStructureKHR original) {
        auto write = load<PFN_vkCmdWriteAccelerationStructuresPropertiesKHR>(
            device, "vkCmdWriteAccelerationStructuresPropertiesKHR");
        vkCmdResetQueryPool(cmd, query, 0, 1);
        write(cmd, 1, &original, VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, query, 0);
    }
    void prepare(VkDeviceSize size) {
        bottom.allocate(physical, device, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, size);
        auto getAddress = load<PFN_vkGetAccelerationStructureDeviceAddressKHR>(
            device, "vkGetAccelerationStructureDeviceAddressKHR");
        VkAccelerationStructureDeviceAddressInfoKHR addr{
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        addr.accelerationStructure = bottom.handle;
        instance.accelerationStructureReference = getAddress(device, &addr);
        if (!instance.accelerationStructureReference)
            throw std::runtime_error("Invalid compacted BLAS device address");
        top.prepareTop(physical, device, instances, {&instance, 1});
        scratch.allocate(physical, device, std::max<VkDeviceSize>(top.scratchSize, 1) + alignment - 1,
                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        top.build.scratchData.deviceAddress = (scratch.gpu + alignment - 1) & ~(alignment - 1);
    }
    bool allocateReplacement(const Structure &original) {
        // Only called after the original build's timeline signal. No WAIT_BIT.
        VkDeviceSize size{};
        auto status = vkGetQueryPoolResults(device, query, 0, 1, sizeof(size), &size, sizeof(size),
                                            VK_QUERY_RESULT_64_BIT);
        vkDestroyQueryPool(device, query, nullptr);
        query = VK_NULL_HANDLE;
        if (status != VK_SUCCESS || !size || size >= original.storage.bytes)
            return false;
        try {
            prepare(size);
        } catch (const std::exception &e) {
            // Both versions must temporarily coexist. Keep the original if
            // there isn't space, without recording any partial replacement.
            std::fprintf(stderr, "Vera compaction fallback (%s)\n", e.what());
            scratch.reset();
            instances.reset();
            top.reset();
            bottom.reset();
            return false;
        }
        return true;
    }
    void record(VkCommandBuffer cmd, uint32_t slot, const Structure &original,
                PFN_vkCmdBuildAccelerationStructuresKHR build) {
        // Re-record the same copy if recording or submission failed. A submitted
        // slot cannot be reused until completion clears pendingSlot.
        if (pendingSlot != slot && (!query || !allocateReplacement(original)))
            return;
        VkCopyAccelerationStructureInfoKHR info{VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR};
        info.src = original.handle;
        info.dst = bottom.handle;
        info.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
        copy(cmd, &info);
        dependency(cmd, VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                   VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
        const auto *range = top.ranges.data();
        build(cmd, 1, &top.build, &range);
        dependency(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                   VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
        pendingSlot = slot;
#if VERA_AUTO_MESHLETS
        if (std::getenv("VERA_TRACE_PROFILE"))
#endif
            std::fprintf(stderr, "Vera compact KHR original=%llu packed=%llu\n",
                         static_cast<unsigned long long>(original.storage.bytes),
                         static_cast<unsigned long long>(bottom.storage.bytes));
    }
};
