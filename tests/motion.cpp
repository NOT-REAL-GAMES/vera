// Analytic motion-image test for a rigid translating actor triangle.
#include "vulkan_fixture.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

using namespace vera_test;
using Mat = std::array<float, 16>;
using Vec4 = std::array<float, 4>;

struct Image {
    vk::UniqueImage image;
    vk::UniqueDeviceMemory memory;
    vk::UniqueImageView view;
    vk::Format format;
    vk::Extent2D extent;
    Image(TestContext &ctx, vk::Extent2D e, vk::Format f, vk::ImageUsageFlags usage) : format(f), extent(e) {
        vk::ImageCreateInfo info({}, vk::ImageType::e2D, f, {e.width, e.height, 1}, 1, 1,
                                 vk::SampleCountFlagBits::e1, vk::ImageTiling::eOptimal, usage);
        image = ctx.device->createImageUnique(info);
        memory = ctx.allocate(ctx.device->getImageMemoryRequirements(*image),
                              vk::MemoryPropertyFlagBits::eDeviceLocal);
        ctx.device->bindImageMemory(*image, *memory, 0);
        view = ctx.device->createImageViewUnique(
            {{}, *image, vk::ImageViewType::e2D, f, {}, {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1}});
    }
    void barrier(vk::CommandBuffer cmd, vk::ImageLayout old, vk::ImageLayout next) const {
        vk::ImageMemoryBarrier bar(vk::AccessFlagBits::eMemoryWrite,
                                   vk::AccessFlagBits::eMemoryWrite | vk::AccessFlagBits::eMemoryRead, old,
                                   next, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, *image,
                                   {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1});
        cmd.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands, vk::PipelineStageFlagBits::eAllCommands,
                            {}, {}, {}, bar);
    }
};

struct HostBuffer {
    vk::UniqueBuffer buffer;
    vk::UniqueDeviceMemory memory;
    void *mapped{};
    vk::DeviceSize bytes{};
    HostBuffer(TestContext &ctx, vk::DeviceSize n, vk::BufferUsageFlags usage)
        : bytes(std::max<vk::DeviceSize>(n, 16)) {
        buffer = ctx.device->createBufferUnique({{}, bytes, usage});
        memory = ctx.allocate(ctx.device->getBufferMemoryRequirements(*buffer),
                              vk::MemoryPropertyFlagBits::eHostVisible |
                                  vk::MemoryPropertyFlagBits::eHostCoherent);
        ctx.device->bindBufferMemory(*buffer, *memory, 0);
        mapped = ctx.device->mapMemory(*memory, 0, bytes);
    }
};

Mat identity() {
    Mat m{};
    m[0] = m[5] = m[10] = m[15] = 1;
    return m;
}
void expectNear(float got, float want, const char *what) {
    expect(std::fabs(got - want) <= 2e-4f * std::max(1.f, std::fabs(want)), what);
}

void writeTriangle(void *bytes, float x, float y, float z) {
    auto *verts = static_cast<std::uint8_t *>(bytes);
    const float points[3][3] = {{x - 1, y - 1, z}, {x + 3, y - 1, z}, {x - 1, y + 3, z}};
    for (int i = 0; i < 3; ++i)
        std::memcpy(verts + i * 36, points[i], 12);
}

void run(TestContext &ctx, const std::vector<uint32_t> &code, const Mat &currentRenderVP,
         const Mat &currentVP, const Mat &previousVP, bool validPrevious, uint32_t visibilityId) {
    constexpr vk::Extent2D extent{96, 64};
    const auto pixels = size_t(extent.width) * extent.height;
    Image visibility(ctx, extent, vk::Format::eR32Uint,
                     vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst);
    Image motion(ctx, extent, vk::Format::eR32G32B32A32Sfloat,
                 vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferSrc);
    HostBuffer current(ctx, 3 * 36, vk::BufferUsageFlagBits::eStorageBuffer);
    HostBuffer previous(ctx, 3 * 36, vk::BufferUsageFlagBits::eStorageBuffer);
    HostBuffer indices(ctx, 3 * 4, vk::BufferUsageFlagBits::eStorageBuffer);
    HostBuffer uniform(ctx, 208, vk::BufferUsageFlagBits::eUniformBuffer);
    writeTriangle(current.mapped, 0, 0, .5f);
    writeTriangle(previous.mapped, .5f, 0, .5f);
    const uint32_t idx[3]{0, 1, 2};
    std::memcpy(indices.mapped, idx, sizeof(idx));
    struct Frame {
        Mat currentRenderVP, currentVP, previousVP;
        std::array<uint32_t, 4> params;
    };
    const Frame frame{
        currentRenderVP, currentVP, previousVP, {extent.width, extent.height, validPrevious ? 1u : 0u, 0u}};
    std::memcpy(uniform.mapped, &frame, sizeof(frame));

    HostBuffer idBuffer(ctx, pixels * 4, vk::BufferUsageFlagBits::eTransferSrc);
    auto *ids = static_cast<uint32_t *>(idBuffer.mapped);
    std::fill_n(ids, pixels, visibilityId);
    HostBuffer readBuffer(ctx, pixels * 16, vk::BufferUsageFlagBits::eTransferDst);
    std::memset(readBuffer.mapped, 0, readBuffer.bytes);

    const vk::DescriptorSetLayoutBinding bindings[] = {
        {0, vk::DescriptorType::eSampledImage, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
        {1, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
        {2, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
        {3, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
        {4, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
        {5, vk::DescriptorType::eUniformBuffer, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
    };
    auto setLayout = ctx.device->createDescriptorSetLayoutUnique({{}, bindings});
    auto layout = ctx.device->createPipelineLayoutUnique({{}, *setLayout});
    const std::array<vk::DescriptorPoolSize, 4> poolSizes{{
        {vk::DescriptorType::eSampledImage, 1},
        {vk::DescriptorType::eStorageImage, 1},
        {vk::DescriptorType::eStorageBuffer, 3},
        {vk::DescriptorType::eUniformBuffer, 1},
    }};
    auto pool = ctx.device->createDescriptorPoolUnique(vk::DescriptorPoolCreateInfo({}, 1, poolSizes));
    auto set = ctx.device->allocateDescriptorSets({*pool, *setLayout}).front();
    VkDescriptorImageInfo visC{nullptr, VkImageView(*visibility.view),
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo outC{nullptr, VkImageView(*motion.view), VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo curC{VkBuffer(*current.buffer), 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo prevC{VkBuffer(*previous.buffer), 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo idxC{VkBuffer(*indices.buffer), 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo frameC{VkBuffer(*uniform.buffer), 0, sizeof(Frame)};
    VkWriteDescriptorSet writes[6]{};
    auto write = [&](uint32_t binding, VkDescriptorType type, const VkDescriptorImageInfo *image,
                     const VkDescriptorBufferInfo *buffer) {
        auto &w = writes[binding];
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet = static_cast<VkDescriptorSet>(set);
        w.dstBinding = binding;
        w.descriptorCount = 1;
        w.descriptorType = type;
        w.pImageInfo = image;
        w.pBufferInfo = buffer;
    };
    write(0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &visC, nullptr);
    write(1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &outC, nullptr);
    write(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &curC);
    write(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &prevC);
    write(4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &idxC);
    write(5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &frameC);
    vkUpdateDescriptorSets(static_cast<VkDevice>(*ctx.device), 6, writes, 0, nullptr);
    auto module = ctx.device->createShaderModuleUnique({{}, code});
    auto pipe = ctx.device
                    ->createComputePipelineUnique(
                        {}, {{}, {{}, vk::ShaderStageFlagBits::eCompute, *module, "motion"}, *layout})
                    .value;

    auto cmd = *ctx.cmd;
    cmd.begin({vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
    visibility.barrier(cmd, vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal);
    vk::BufferImageCopy region(0, 0, 0, {vk::ImageAspectFlagBits::eColor, 0, 0, 1}, {},
                               vk::Extent3D(extent.width, extent.height, 1));
    cmd.copyBufferToImage(*idBuffer.buffer, *visibility.image, vk::ImageLayout::eTransferDstOptimal, region);
    visibility.barrier(cmd, vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eShaderReadOnlyOptimal);
    motion.barrier(cmd, vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral);
    cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *pipe);
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *layout, 0, set, {});
    cmd.dispatch((extent.width + 7) / 8, (extent.height + 7) / 8, 1);
    motion.barrier(cmd, vk::ImageLayout::eGeneral, vk::ImageLayout::eTransferSrcOptimal);
    cmd.copyImageToBuffer(*motion.image, vk::ImageLayout::eTransferSrcOptimal, *readBuffer.buffer, region);
    cmd.end();
    vk::SubmitInfo submit;
    submit.setCommandBuffers(cmd);
    ctx.queue.submit(submit);
    ctx.queue.waitIdle();

    const auto *out = static_cast<const float *>(readBuffer.mapped);
    const bool actorPixel = visibilityId != 0 && visibilityId != 0xffffffffu;
    for (size_t i = 0; i < pixels; ++i) {
        const int x = int(i % extent.width), y = int(i / extent.width);
        Vec4 want{0, 0, 0, 0};
        if (actorPixel) {
            if (!validPrevious) {
                want = {0, 0, 0, -1};
            } else {
                const float ux = (float(x) + .5f) / float(extent.width) + .25f;
                const float uy = (float(y) + .5f) / float(extent.height);
                want = (ux >= 1.f || ux < 0.f || uy >= 1.f || uy < 0.f) ? Vec4{0, 0, 0, -1}
                                                                        : Vec4{.25f, 0, .5f, 1};
            }
        }
        for (int c = 0; c < 4; ++c) {
            if (std::fabs(out[i * 4 + c] - want[c]) > 2e-4f * std::max(1.f, std::fabs(want[c]))) {
                std::cerr << "validPrev=" << validPrevious << " visId=" << std::hex << visibilityId
                          << std::dec << " pixel " << i << " got (" << out[i * 4] << ',' << out[i * 4 + 1]
                          << ',' << out[i * 4 + 2] << ',' << out[i * 4 + 3] << ") expected (" << want[0]
                          << ',' << want[1] << ',' << want[2] << ',' << want[3] << ")\n";
                expect(false, "motion vector mismatch");
            }
        }
    }
}

int main(int argc, char **argv) try {
    expect(argc == 2, "usage: motion-test motionCS.spv");
    auto code = shader(argv[1]);
    TestContext ctx;
    const Mat identityVP = identity();
    run(ctx, code, identityVP, identityVP, identityVP, true, 0x80000000u);
    run(ctx, code, identityVP, identityVP, identityVP, false, 0x80000000u);
    run(ctx, code, identityVP, identityVP, identityVP, true, 0u);
    run(ctx, code, identityVP, identityVP, identityVP, true, 0xffffffffu);
    std::cout << "motion vector checks passed\n";
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
