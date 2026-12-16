// Synthetic depth oracle. A single uncovered pixel must preserve all distant
// clusters whose bounds overlap it, including clusters using the coarse level.
#include "cull.hpp"
#include "cullCS.hpp"
#include "vulkan_fixture.hpp"
#include <algorithm>
#include <cstring>
#include <glm/ext.hpp>

using namespace vera_test;
namespace {
constexpr uint32_t width = 105, height = 71;
constexpr auto stride = vera::Culler::trianglesPerCluster * 3u;

struct Staging {
    vk::UniqueDeviceMemory mem;
    vk::UniqueBuffer buffer;
    Staging(TestContext &ctx, size_t bytes, vk::BufferUsageFlags flags) {
        buffer = ctx.device->createBufferUnique({{}, bytes, flags});
        mem = ctx.allocate(ctx.device->getBufferMemoryRequirements(*buffer),
                           vk::MemoryPropertyFlagBits::eHostVisible |
                               vk::MemoryPropertyFlagBits::eHostCoherent);
        ctx.device->bindBufferMemory(*buffer, *mem, 0);
    }
};

void checkPyramid(TestContext &ctx) {
    std::vector<vera::assets::Vertex> vertices;
    std::vector<uint32_t> indices;
    auto add = [&](float x, float z, float halfWidth, float z2) {
        const auto base = uint32_t(vertices.size());
        vertices.push_back({{x - halfWidth, -halfWidth, z}, {}, {}, 0});
        vertices.push_back({{x + halfWidth, -halfWidth, z}, {}, {}, 0});
        vertices.push_back({{x, halfWidth, z2}, {}, {}, 0});
        for (uint32_t i = 0; i < stride; ++i)
            indices.push_back(base + i % 3);
    };
    add(0, -2, .5f, -2);       // near bin
    add(0, -40, .5f, .1f);     // crosses the eye plane
    add(0, -30, .25f, -30);    // 8x8 tile test
    add(0, -30, 12, -30);      // 32x32 tile test
    add(29.7f, -30, .3f, -30); // partial edge tiles
    add(40, -30, .3f, -30);    // outside
    auto vp = glm::perspectiveRH_ZO(glm::half_pi<float>(), 1.f, .06f, 1000.f);
    vera::Culler pass(ctx.gpu, *ctx.device, vera::spv::cullCS, vertices, indices, true, true,
                      {width, height});
    expect(pass.hierarchical(), "HiZ disabled");
    auto resultSize = sizeof(uint32_t) + pass.clusters() * sizeof(VkDrawIndexedIndirectCommand);
    Staging result(ctx, resultSize, vk::BufferUsageFlagBits::eTransferDst);
    Staging input(ctx, width * height * 4, vk::BufferUsageFlagBits::eTransferSrc);
    const vk::Extent3D extent(width, height, 1);
    constexpr auto format = vk::Format::eD32Sfloat;
    vk::UniqueDeviceMemory mem;
    auto image = ctx.device->createImageUnique(
        {{},
         vk::ImageType::e2D,
         format,
         extent,
         1,
         1,
         vk::SampleCountFlagBits::e1,
         vk::ImageTiling::eOptimal,
         vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled});
    mem = ctx.allocate(ctx.device->getImageMemoryRequirements(*image),
                       vk::MemoryPropertyFlagBits::eDeviceLocal);
    ctx.device->bindImageMemory(*image, *mem, 0);
    vk::ImageSubresourceRange range(vk::ImageAspectFlagBits::eDepth, 0, 1, 0, 1);
    auto view = ctx.device->createImageViewUnique({{}, *image, vk::ImageViewType::e2D, format, {}, range});
    auto cmd = *ctx.cmd;
    for (uint32_t frame = 0; frame < 5; ++frame) {
        const uint32_t slot = frame % vera::Culler::slots;
        auto *z = static_cast<float *>(ctx.device->mapMemory(*input.mem, 0, width * height * 4));
        std::fill_n(z, width * height, .8f);
        if (frame == 1)
            z[height / 2 * width + width / 2] = 1;
        if (frame == 2)
            z[height / 2 * width + (width - 1)] = 1;
        if (frame == 3) {
            auto clip = vp * glm::vec4(0, 0, -30, 1);
            std::fill_n(z, width * height, clip.z / clip.w); // equal depth must survive
        }
        ctx.device->unmapMemory(*input.mem);
        cmd.begin({vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        auto move = [&](vk::ImageLayout a, vk::ImageLayout b, vk::AccessFlags src, vk::AccessFlags dst) {
            vk::ImageMemoryBarrier bar(src, dst, a, b, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
                                       *image, range);
            cmd.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                                vk::PipelineStageFlagBits::eAllCommands, {}, {}, {}, bar);
        };
        move(vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal, {},
             vk::AccessFlagBits::eTransferWrite);
        cmd.copyBufferToImage(
            *input.buffer, *image, vk::ImageLayout::eTransferDstOptimal,
            vk::BufferImageCopy(0, 0, 0, {vk::ImageAspectFlagBits::eDepth, 0, 0, 1}, {}, extent));
        move(vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
             vk::AccessFlagBits::eTransferWrite, vk::AccessFlagBits::eShaderRead);
        pass.record(cmd, vp, slot, *view);
        auto check = [&](uint32_t mask) {
            pass.copyCommands(cmd, slot, *result.buffer);
            cmd.end();
            vk::SubmitInfo submit;
            submit.setCommandBuffers(cmd);
            ctx.queue.submit(submit);
            ctx.queue.waitIdle();
            auto *data = static_cast<const uint32_t *>(ctx.device->mapMemory(*result.mem, 0, resultSize));
            expect(*data <= pass.clusters(), "count overflow");
            uint32_t actual = 0;
            for (uint32_t i = 0; i < *data; ++i) {
                VkDrawIndexedIndirectCommand draw;
                std::memcpy(&draw, data + 1 + 5 * i, sizeof(draw));
                auto cluster = draw.firstIndex / stride;
                expect(cluster < pass.clusters() && !(actual & (1u << cluster)) &&
                           draw.firstInstance == draw.firstIndex / 3,
                       "bad HiZ command");
                actual |= 1u << cluster;
            }
            ctx.device->unmapMemory(*result.mem);
            expect(actual == mask, "unexpected HiZ survivors");
        };
        check(3);
        cmd.begin({vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        pass.retest(cmd, vp, slot);
        const uint32_t farMasks[] = {0, 12, 16, 28, 0};
        check(farMasks[frame]);
    }
}
} // namespace

int main() try {
    TestContext ctx;
    checkPyramid(ctx);
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
