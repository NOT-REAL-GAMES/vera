#pragma once
#include "core.hpp"

namespace vera {
// A single ray generation shader executes inline queries. The caller provides
// a raygen-compatible layout, push constants and resource transitions.
struct SerPipeline {
    Pipeline pipeline;
    Buffer sbt;
    VkStridedDeviceAddressRegionKHR raygen{};
    PFN_vkCmdTraceRaysKHR traceRays{};
    uint32_t maxInvocations{};

    void init(Context &ctx, VkPipelineLayout layout, Shader shader) {
        require(!pipeline.h && !sbt.buffer.h, "raygen pipeline already initialized");
        auto create = ctx.fn<PFN_vkCreateRayTracingPipelinesKHR>("vkCreateRayTracingPipelinesKHR");
        auto handles =
            ctx.fn<PFN_vkGetRayTracingShaderGroupHandlesKHR>("vkGetRayTracingShaderGroupHandlesKHR");
        auto trace = ctx.fn<PFN_vkCmdTraceRaysKHR>("vkCmdTraceRaysKHR");
        VkPhysicalDeviceRayTracingPipelinePropertiesKHR rt{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR};
        VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &rt};
        vkGetPhysicalDeviceProperties2(ctx.physical, &props);
        require(rt.maxRayRecursionDepth && rt.shaderGroupHandleSize && rt.shaderGroupHandleAlignment &&
                    rt.shaderGroupBaseAlignment,
                "missing ray tracing pipeline properties");

        Handle<VkShaderModule, vkDestroyShaderModule> module;
        VkShaderModuleCreateInfo mc{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mc.codeSize = shader.bytes.size_bytes();
        mc.pCode = shader.bytes.data();
        VK(vkCreateShaderModule(ctx.device, &mc, nullptr, module.put(ctx.device)));
        VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stage.stage = VK_SHADER_STAGE_RAYGEN_BIT_KHR;
        stage.module = module;
        stage.pName = shader.name;
        VkRayTracingShaderGroupCreateInfoKHR group{
            VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR};
        group.type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
        group.generalShader = 0;
        group.closestHitShader = group.anyHitShader = group.intersectionShader = VK_SHADER_UNUSED_KHR;
        VkRayTracingPipelineCreateInfoKHR ci{VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR};
        ci.stageCount = ci.groupCount = 1;
        ci.pStages = &stage;
        ci.pGroups = &group;
        ci.maxPipelineRayRecursionDepth = 1;
        ci.layout = layout;
        Pipeline next;
        VK(create(ctx.device, VK_NULL_HANDLE, ctx.pipelineCache, 1, &ci, nullptr, next.put(ctx.device)));

        // Align the actual device address inside the buffer. A single raygen
        // record must have size == stride, including any handle padding.
        const VkDeviceSize align = rt.shaderGroupHandleAlignment;
        const VkDeviceSize base = rt.shaderGroupBaseAlignment;
        const VkDeviceSize stride = (rt.shaderGroupHandleSize + align - 1) & ~(align - 1);
        require(stride <= rt.maxShaderGroupStride, "raygen record exceeds maximum shader group stride");
        sbt.init(ctx, stride + base - 1,
                 VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);
        VkBufferDeviceAddressInfo addressInfo{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
        addressInfo.buffer = sbt.buffer;
        const auto address = vkGetBufferDeviceAddress(ctx.device, &addressInfo);
        require(address != 0, "missing shader binding table address");
        const auto offset = (base - address % base) % base;
        // Buffer::init supplies host-coherent storage, populated before submission.
        VK(handles(ctx.device, next, 0, 1, rt.shaderGroupHandleSize,
                   static_cast<char *>(sbt.mapped) + offset));
        raygen = {address + offset, stride, stride};
        maxInvocations = rt.maxRayDispatchInvocationCount;
        traceRays = trace;
        *pipeline.put(ctx.device) = std::exchange(next.h, VK_NULL_HANDLE);
    }

    void trace(VkCommandBuffer cmd, VkPipelineLayout layout, VkDescriptorSet set, VkExtent2D extent) const {
        require(traceRays && uint64_t(extent.width) * extent.height <= maxInvocations,
                "invalid raygen dispatch");
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, layout, 0, 1, &set, 0, nullptr);
        const VkStridedDeviceAddressRegionKHR empty{};
        traceRays(cmd, &raygen, &empty, &empty, &empty, extent.width, extent.height, 1);
    }
};
} // namespace vera
