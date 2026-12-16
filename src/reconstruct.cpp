#include "reconstruct.hpp"

#include <array>
#include <stdexcept>
#include <string>

namespace vera {
namespace {

constexpr uint32_t slotCount = 3;
constexpr std::array bindings = {
    VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
    VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER,       VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE};

struct Frame {
    glm::mat4 previousFromCurrent;
    VkExtent2D inputSize;
    VkExtent2D outputSize;
    glm::vec2 jitter;
    uint32_t preset;
    uint32_t flags;
};
static_assert(sizeof(Frame) == 96 && offsetof(Frame, jitter) == 80);

void check(VkResult result, const char *what) {
    if (result != VK_SUCCESS) {
        throw std::runtime_error(std::string("reconstruction ") + what + " failed (" +
                                 std::to_string(result) + ")");
    }
}

struct Attachment {
    VkImage image{};
    VkDeviceMemory memory{};
    VkImageView view{};
};

void makeAttachment(VkDevice device, const VkPhysicalDeviceMemoryProperties &memory, VkExtent2D size,
                    VkFormat format, Attachment &attachment) {
    VkImageCreateInfo image{};
    image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = format;
    image.extent = {size.width, size.height, 1};
    image.mipLevels = 1;
    image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    check(vkCreateImage(device, &image, nullptr, &attachment.image), "history image");

    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(device, attachment.image, &req);
    uint32_t i = 0;
    while (i < memory.memoryTypeCount) {
        if ((req.memoryTypeBits & (1u << i)) &&
            (memory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            break;
        ++i;
    }
    if (i == memory.memoryTypeCount)
        throw std::runtime_error("No device-local history memory");
    const VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, i};
    check(vkAllocateMemory(device, &allocation, nullptr, &attachment.memory), "history memory");
    check(vkBindImageMemory(device, attachment.image, attachment.memory, 0), "history bind");

    VkImageViewCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = attachment.image;
    view.format = format;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    check(vkCreateImageView(device, &view, nullptr, &attachment.view), "history view");
}
} // namespace

struct Reconstruct::Impl {
    VkDevice device{};
    VkExtent2D input{}, output{};
    std::array<Attachment, 4> history{};
    VkDescriptorSetLayout setLayout{};
    VkDescriptorPool pool{};
    VkDescriptorSet sets[slotCount]{};
    VkSampler sampler{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    uint32_t write = 0;
    uint32_t previousPreset = 0;
    bool previousJittered = false;
    bool initialized = false;

    ~Impl() {
        vkDestroyPipeline(device, pipeline, nullptr);
        vkDestroyPipelineLayout(device, layout, nullptr);
        vkDestroyDescriptorPool(device, pool, nullptr);
        vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
        vkDestroySampler(device, sampler, nullptr);
        for (const auto &item : history) {
            vkDestroyImageView(device, item.view, nullptr);
            vkDestroyImage(device, item.image, nullptr);
            vkFreeMemory(device, item.memory, nullptr);
        }
    }

    void prepareHistory(VkCommandBuffer cmd) const {
        // Even when the CPU is recording several frames ahead, the two pairs
        // only ping-pong on one queue. Serialize this dispatch with the previous
        // history reads (WAR) and make the previous writes visible (RAW).
        std::array<VkImageMemoryBarrier2, 4> barriers{};
        for (size_t i = 0; i < barriers.size(); ++i) {
            auto &barrier = barriers[i];
            barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
            barrier.image = history[i].image;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            const bool target = (i / 2 == write);
            barrier.oldLayout = !initialized ? VK_IMAGE_LAYOUT_UNDEFINED
                                : target     ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                             : VK_IMAGE_LAYOUT_GENERAL;
            barrier.newLayout = target ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            if (initialized) {
                barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
                barrier.srcAccessMask =
                    target ? VK_ACCESS_2_SHADER_SAMPLED_READ_BIT : VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            }
            barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            barrier.dstAccessMask =
                target ? VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT : VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        }
        VkDependencyInfo dep{};
        dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dep.imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size());
        dep.pImageMemoryBarriers = barriers.data();
        vkCmdPipelineBarrier2(cmd, &dep);
    }
};

Reconstruct::Reconstruct(VkPhysicalDevice physical, VkDevice device, VkExtent2D inputSize,
                         VkExtent2D outputSize, std::span<const uint32_t> spirv) {
    if (!device || !physical || !inputSize.width || !inputSize.height || !outputSize.width ||
        !outputSize.height || spirv.empty())
        throw std::invalid_argument("Invalid reconstruction configuration");

    impl_ = std::make_unique<Impl>();
    auto &p = *impl_;
    p.device = device;
    p.input = inputSize;
    p.output = outputSize;

    VkPhysicalDeviceMemoryProperties props;
    vkGetPhysicalDeviceMemoryProperties(physical, &props);
    for (size_t i = 0; i < p.history.size(); ++i) {
        makeAttachment(device, props, outputSize,
                       (i & 1) ? VK_FORMAT_R32_SFLOAT : VK_FORMAT_R16G16B16A16_SFLOAT, p.history[i]);
    }

    VkSamplerCreateInfo sampler{};
    sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    check(vkCreateSampler(device, &sampler, nullptr, &p.sampler), "linear sampler");

    std::array<VkDescriptorSetLayoutBinding, bindings.size()> descriptors{};
    for (uint32_t i = 0; i < bindings.size(); ++i)
        descriptors[i] = {i, bindings[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    const VkDescriptorSetLayoutCreateInfo descriptorInfo{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
        static_cast<uint32_t>(descriptors.size()), descriptors.data()};
    check(vkCreateDescriptorSetLayout(device, &descriptorInfo, nullptr, &p.setLayout), "layout");

    const VkDescriptorPoolSize counts[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, slotCount * 5},
                                           {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, slotCount * 3},
                                           {VK_DESCRIPTOR_TYPE_SAMPLER, slotCount}};
    const VkDescriptorPoolCreateInfo poolInfo{
        VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, slotCount, 3, counts};
    check(vkCreateDescriptorPool(device, &poolInfo, nullptr, &p.pool), "pool");
    std::array<VkDescriptorSetLayout, slotCount> layouts;
    layouts.fill(p.setLayout);
    const VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, p.pool,
                                              slotCount, layouts.data()};
    check(vkAllocateDescriptorSets(device, &setInfo, p.sets), "sets");

    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Frame)};
    const VkPipelineLayoutCreateInfo pipelineInfo{
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &p.setLayout, 1, &range};
    check(vkCreatePipelineLayout(device, &pipelineInfo, nullptr, &p.layout), "pipeline layout");
    const VkShaderModuleCreateInfo shaderInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0,
                                              spirv.size_bytes(), spirv.data()};
    VkShaderModule shader{};
    check(vkCreateShaderModule(device, &shaderInfo, nullptr, &shader), "module");
    VkComputePipelineCreateInfo compute{};
    compute.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    compute.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                     nullptr,
                     0,
                     VK_SHADER_STAGE_COMPUTE_BIT,
                     shader,
                     "reconstruct",
                     nullptr};
    compute.layout = p.layout;
    auto result = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &compute, nullptr, &p.pipeline);
    vkDestroyShaderModule(device, shader, nullptr);
    check(result, "compute pipeline");
}

Reconstruct::~Reconstruct() = default;

glm::vec2 Reconstruct::jitter(uint32_t frame) {
    auto halton = [](uint32_t index, uint32_t base) {
        float f = 1, value = 0;
        while (index) {
            f /= static_cast<float>(base);
            value += static_cast<float>(index % base) * f;
            index /= base;
        }
        return value - .5f;
    };
    const uint32_t index = 1u + frame % 32u;
    return {halton(index, 2), halton(index, 3)};
}

glm::mat4 Reconstruct::jitteredProjection(const glm::mat4 &vp, VkExtent2D size, uint32_t frame) {
    const glm::vec2 offset = 2.f * jitter(frame) / glm::vec2(size.width, size.height);
    glm::mat4 shifted = vp;
    for (int i = 0; i < 4; ++i) {
        shifted[i][0] += offset.x * vp[i][3];
        shifted[i][1] += offset.y * vp[i][3];
    }
    return shifted;
}

void Reconstruct::record(VkCommandBuffer cmd, uint32_t slot, VkImageView color, VkImageView depth,
                         VkImageView output, const glm::mat4 &previousViewProjection,
                         const glm::mat4 &currentViewProjection, uint32_t frame, uint32_t preset, bool reset,
                         bool jittered, VkImageView motion, bool denoised) {
    auto &p = *impl_;
    if (slot >= slotCount || preset > 3 || !cmd || !color || !depth || !output || color == output ||
        depth == output || motion == output)
        throw std::invalid_argument("Invalid reconstruction dispatch");

    p.prepareHistory(cmd);
    const auto read = (1u - p.write) * 2u;
    const auto write = p.write * 2u;
    constexpr auto ro = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    constexpr auto rw = VK_IMAGE_LAYOUT_GENERAL;
    const VkDescriptorImageInfo infos[] = {{VK_NULL_HANDLE, color, ro},
                                           {VK_NULL_HANDLE, depth, ro},
                                           {VK_NULL_HANDLE, p.history[read].view, ro},
                                           {VK_NULL_HANDLE, p.history[read + 1].view, ro},
                                           {p.sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
                                           {VK_NULL_HANDLE, p.history[write].view, rw},
                                           {VK_NULL_HANDLE, p.history[write + 1].view, rw},
                                           {VK_NULL_HANDLE, output, rw},
                                           {VK_NULL_HANDLE, motion ? motion : color, ro}};
    std::array<VkWriteDescriptorSet, bindings.size()> writes{};
    for (uint32_t i = 0; i < writes.size(); ++i)
        writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                     nullptr,
                     p.sets[slot],
                     i,
                     0,
                     1,
                     bindings[i],
                     &infos[i],
                     nullptr,
                     nullptr};
    vkUpdateDescriptorSets(p.device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);

    reset = reset || !p.initialized || p.previousPreset != preset || p.previousJittered != jittered;
    // Subtracting two large world-space translations in float can move a
    // stationary pixel by a fraction of a texel, compounding blur each frame.
    const bool stationary = previousViewProjection == currentViewProjection;
    const auto reprojection =
        stationary
            ? glm::mat4(1)
            : glm::mat4(glm::dmat4(previousViewProjection) * glm::inverse(glm::dmat4(currentViewProjection)));
    const Frame constants{reprojection,
                          p.input,
                          p.output,
                          jittered ? jitter(frame) : glm::vec2(0),
                          preset,
                          uint32_t(reset) | (uint32_t(jittered) << 1) | (motion ? 4u : 0u) |
                              (stationary ? 8u : 0u) | (denoised ? 16u : 0u)};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, 1, &p.sets[slot], 0, nullptr);
    vkCmdPushConstants(cmd, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Frame), &constants);
    vkCmdDispatch(cmd, (p.output.width + 7) / 8, (p.output.height + 7) / 8, 1);

    p.write ^= 1;
    p.previousPreset = preset;
    p.previousJittered = jittered;
    p.initialized = true;
}
} // namespace vera
