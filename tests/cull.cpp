// Exercise the actual GPU command stream using synthetic clusters and a CPU oracle.
#include "cull.hpp"
#include "vulkan_fixture.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <glm/gtc/matrix_transform.hpp>

using namespace vera_test;
namespace {
constexpr auto stride = vera::Culler::trianglesPerCluster * 3u;

struct Box {
    glm::vec3 low, high;
    // The shader uses the support corner of each plane. Independently test
    // all eight corners in Vulkan clip coordinates, including z in [0,w].
    bool visible(const glm::mat4 &vp) const {
        std::array<bool, 6> inside{};
        for (unsigned mask = 0; mask < 8; ++mask) {
            auto q = vp * glm::vec4(mask & 1 ? low.x : high.x, mask & 2 ? low.y : high.y,
                                    mask & 4 ? low.z : high.z, 1);
            inside[0] |= q.x >= -q.w;
            inside[1] |= q.x <= q.w;
            inside[2] |= q.y >= -q.w;
            inside[3] |= q.y <= q.w;
            inside[4] |= q.z >= 0;
            inside[5] |= q.z <= q.w;
        }
        return std::ranges::all_of(inside, [](bool v) { return v; });
    }
};

struct Batch {
    std::vector<Box> boxes;
    std::vector<vera::assets::Vertex> vertices;
    std::vector<uint32_t> indices;
    Batch() {
        const glm::vec3 half(.1f);
        auto box = [&](glm::vec3 center, uint32_t count = stride) {
            const Box b{center - half, center + half};
            boxes.push_back(b);
            auto first = static_cast<uint32_t>(vertices.size());
            vertices.push_back({{b.low.x, b.low.y, b.low.z}, {}, {}, 0});
            vertices.push_back({{b.high.x, b.low.y, b.high.z}, {}, {}, 0});
            vertices.push_back({{b.low.x, b.high.y, b.high.z}, {}, {}, 0});
            for (uint32_t i = 0; i < count; ++i)
                indices.push_back(first + i % 3);
        };
        // Cross a dispatch boundary and exercise all planes under translation.
        for (int x = -4; x <= 4; ++x)
            for (int y = -4; y <= 4; ++y)
                box({.4f * x, .4f * y, .5f});
        box({0, 0, -.2f});
        box({0, 0, 0});
        box({0, 0, 1});
        box({0, 0, 1.5f});
        box({1, 0, .5f});
        box({0, 0, .5f}, 3); // partial last cluster
    }
};

void run(TestContext &ctx, const std::vector<uint32_t> &code, const Batch &batch, bool compact,
         bool primitiveBase) {
    vera::Culler pass(ctx.gpu, *ctx.device, code, batch.vertices, batch.indices, compact, primitiveBase);
    const auto clusters = pass.clusters();
    expect(clusters == batch.boxes.size() && pass.compact() == compact, "bad cluster configuration");
    auto bytes = sizeof(uint32_t) + clusters * sizeof(VkDrawIndexedIndirectCommand);
    vk::UniqueDeviceMemory memory;
    auto results = ctx.device->createBufferUnique({{}, bytes, vk::BufferUsageFlagBits::eTransferDst});
    memory =
        ctx.allocate(ctx.device->getBufferMemoryRequirements(*results),
                     vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);
    ctx.device->bindBufferMemory(*results, *memory, 0);
    auto *data = static_cast<const uint32_t *>(ctx.device->mapMemory(*memory, 0, bytes));
    const glm::mat4 identity(1);
    const std::array matrices = {identity,
                                 glm::translate(identity, glm::vec3(-.33f, .14f, -.41f)),
                                 glm::scale(glm::translate(identity, glm::vec3(0, 0, .5f)), glm::vec3(.1f)),
                                 glm::translate(identity, glm::vec3(88, 0, 0)), // empty, slot reused
                                 glm::perspectiveRH_ZO(1.2f, 1.4f, .02f, 300.f) *
                                     glm::lookAtRH(glm::vec3(2, 1, 1), glm::vec3(0), glm::vec3(0, 1, 0)),
                                 identity};
    auto cmd = *ctx.cmd;
    for (uint32_t frame = 0; frame < matrices.size(); ++frame) {
        const auto slot = frame % vera::Culler::slots;
        const auto &vp = matrices[frame];
        cmd.begin({vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        pass.record(cmd, vp, slot);
        pass.copyCommands(cmd, slot, *results);
        cmd.end();
        vk::SubmitInfo submit;
        submit.setCommandBuffers(cmd);
        ctx.queue.submit(submit);
        ctx.queue.waitIdle();
        const uint32_t n = compact ? data[0] : clusters;
        expect(n <= clusters, "append overflow");
        if (!compact)
            expect(data[0] == 0, "unexpected count");
        std::vector<bool> actual(clusters);
        for (uint32_t i = 0; i < n; ++i) {
            VkDrawIndexedIndirectCommand draw;
            std::memcpy(&draw, data + 1 + 5 * i, sizeof(draw));
            const auto key = draw.firstIndex / stride;
            expect(key < clusters && draw.firstIndex % stride == 0, "bad cluster offset");
            expect(!actual[key] && (compact || key == i), "duplicate or reordered command");
            expect(draw.instanceCount <= 1 && (!compact || draw.instanceCount == 1),
                   "incorrect instance count");
            expect(draw.vertexOffset == 0, "bad vertex offset");
            expect(draw.firstInstance == (primitiveBase ? draw.firstIndex / 3u : 0u), "bad primitive base");
            expect(draw.indexCount == std::min<size_t>(stride, batch.indices.size() - draw.firstIndex),
                   "bad index count");
            actual[key] = draw.instanceCount != 0;
        }
        for (uint32_t i = 0; i < clusters; ++i)
            expect(actual[i] == batch.boxes[i].visible(vp), "GPU visibility differs from CPU box test");
    }
    ctx.device->unmapMemory(*memory);
}
} // namespace

int main(int argc, char **argv) try {
    expect(argc == 2, "usage: cull-test cull.spv");
    auto code = shader(argv[1]);
    TestContext ctx;
    Batch batch;
    for (bool primitiveBase : {false, true})
        for (bool compact : {false, true})
            run(ctx, code, batch, compact, primitiveBase);
    bool caught = false;
    try {
        batch.indices[0] = UINT32_MAX;
        vera::Culler invalid(ctx.gpu, *ctx.device, code, batch.vertices, batch.indices);
    } catch (const std::runtime_error &) {
        caught = true;
    }
    expect(caught, "invalid geometry accepted");
    std::cout << "GPU culling checks passed\n";
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
