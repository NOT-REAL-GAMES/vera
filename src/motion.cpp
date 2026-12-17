#include "motion.hpp"

#include <array>
#include <cstddef>
#include <cstring>
#include <stdexcept>
#include <string>

namespace vera {
namespace {
struct Frame {
    glm::mat4 currentRenderVP;
    glm::mat4 currentVP;
    glm::mat4 previousVP;
    glm::uvec4 params;
};
static_assert(sizeof(Frame) == 208 && offsetof(Frame, params) == 192);

void verify(VkResult result, const char *what) {
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::string("motion vectors ") + what + " failed (" +
                                 std::to_string(result) + ")");
}
} // namespace

struct MotionVectors::Impl {
    VkDevice device{};
    VkExtent2D input{};
    Buffer frames[3];
    VkDescriptorSetLayout setLayout{};
    VkDescriptorPool pool{};
    VkDescriptorSet sets[3]{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};

    ~Impl() {
        vkDestroyPipeline(device, pipeline, nullptr);
        vkDestroyPipelineLayout(device, layout, nullptr);
        vkDestroyDescriptorPool(device, pool, nullptr);
        vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
    }
};

MotionVectors::MotionVectors(Context &ctx, VkExtent2D input, std::span<const std::uint32_t> spirv) {
    if (!ctx.device || !input.width || !input.height || spirv.empty())
        throw std::invalid_argument("Invalid motion vector configuration");
    impl_ = std::make_unique<Impl>();
    auto &p = *impl_;
    p.device = ctx.device;
    p.input = input;
    constexpr auto stage = VK_SHADER_STAGE_COMPUTE_BIT;
    std::array<VkDescriptorSetLayoutBinding, 6> bindings{{
        {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, stage, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, stage, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stage, nullptr},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stage, nullptr},
        {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stage, nullptr},
        {5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, stage, nullptr},
    }};
    const VkDescriptorSetLayoutCreateInfo descriptorInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                         nullptr, 0, static_cast<uint32_t>(bindings.size()),
                                                         bindings.data()};
    verify(vkCreateDescriptorSetLayout(p.device, &descriptorInfo, nullptr, &p.setLayout), "layout");
    const VkDescriptorPoolSize counts[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 3},
                                           {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3},
                                           {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 9},
                                           {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 3}};
    const VkDescriptorPoolCreateInfo poolInfo{
        VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 3, 4, counts};
    verify(vkCreateDescriptorPool(p.device, &poolInfo, nullptr, &p.pool), "pool");
    std::array<VkDescriptorSetLayout, 3> layouts;
    layouts.fill(p.setLayout);
    const VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, p.pool,
                                              3, layouts.data()};
    verify(vkAllocateDescriptorSets(p.device, &setInfo, p.sets), "sets");
    const VkPipelineLayoutCreateInfo pipelineInfo{
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &p.setLayout, 0, nullptr};
    verify(vkCreatePipelineLayout(p.device, &pipelineInfo, nullptr, &p.layout), "pipeline layout");
    const VkShaderModuleCreateInfo shaderInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0,
                                              spirv.size_bytes(), spirv.data()};
    VkShaderModule shader{};
    verify(vkCreateShaderModule(p.device, &shaderInfo, nullptr, &shader), "module");
    VkComputePipelineCreateInfo compute{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    compute.stage = {
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, stage, shader, "motion"};
    compute.layout = p.layout;
    const auto result =
        vkCreateComputePipelines(p.device, ctx.pipelineCache, 1, &compute, nullptr, &p.pipeline);
    vkDestroyShaderModule(p.device, shader, nullptr);
    verify(result, "compute pipeline");
    for (auto &frame : p.frames)
        frame.init(ctx, sizeof(Frame), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
}

MotionVectors::~MotionVectors() = default;

void MotionVectors::record(VkCommandBuffer cmd, uint32_t slot, VkImageView visibility, VkImageView output,
                           VkBuffer currentVertices, VkBuffer previousVertices, VkBuffer indices,
                           const glm::mat4 &currentRenderVP, const glm::mat4 &currentVP,
                           const glm::mat4 &previousVP, bool validPrevious) {
    auto &p = *impl_;
    if (slot >= 3 || !cmd || !visibility || !output || !currentVertices || !previousVertices || !indices)
        throw std::invalid_argument("Invalid motion vector dispatch");
    const Frame frame{
        currentRenderVP, currentVP, previousVP, {p.input.width, p.input.height, validPrevious ? 1u : 0u, 0u}};
    std::memcpy(p.frames[slot].mapped, &frame, sizeof(frame));
    VkDescriptorImageInfo visInfo{VK_NULL_HANDLE, visibility, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo outInfo{VK_NULL_HANDLE, output, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo curInfo{currentVertices, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo prevInfo{previousVertices, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo idxInfo{indices, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo frameInfo{p.frames[slot].buffer, 0, sizeof(Frame)};
    VkWriteDescriptorSet writes[6]{};
    auto write = [&](uint32_t i, VkDescriptorType type, const VkDescriptorImageInfo *image,
                     const VkDescriptorBufferInfo *buffer) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = p.sets[slot];
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = type;
        writes[i].pImageInfo = image;
        writes[i].pBufferInfo = buffer;
    };
    write(0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &visInfo, nullptr);
    write(1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &outInfo, nullptr);
    write(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &curInfo);
    write(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &prevInfo);
    write(4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &idxInfo);
    write(5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &frameInfo);
    vkUpdateDescriptorSets(p.device, 6, writes, 0, nullptr);

    VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(cmd, &dep);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, 1, &p.sets[slot], 0, nullptr);
    vkCmdDispatch(cmd, (p.input.width + 7) / 8, (p.input.height + 7) / 8, 1);
}

} // namespace vera
