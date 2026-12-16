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
    uint32_t first, count, material = 0;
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
    std::vector<vera::assets::Material> materials;
    // 'mixed' alternates two materials between full-size clusters.
    explicit Batch(bool ordered = false, bool mixed = false) {
        const glm::vec3 half(.1f);
        auto box = [&](glm::vec3 center, uint32_t count = stride, uint32_t material = 0) {
            const Box b{center - half, center + half, uint32_t(indices.size()), count, material};
            boxes.push_back(b);
            auto first = static_cast<uint32_t>(vertices.size());
            vertices.push_back({{b.low.x, b.low.y, b.low.z}, {}, {}, material});
            vertices.push_back({{b.high.x, b.low.y, b.high.z}, {}, {}, material});
            vertices.push_back({{b.low.x, b.high.y, b.high.z}, {}, {}, material});
            for (uint32_t i = 0; i < count; ++i)
                indices.push_back(first + i % 3);
        };
        if (ordered) {
            materials.resize(2);
            materials[0].values[vera::assets::Material::alpha_cutoff] = 0;
            materials[1].values[vera::assets::Material::alpha_cutoff] = .5f;
            // Interleave whole opaque groups with cutouts spanning several depth bins
            // and workgroups. The last 37 triangles must produce two more draws.
            for (int i = 0; i < 14; ++i) {
                box({0, 0, -4});
                for (float z : {-12.f, -4.f, -1.25f, -.5f})
                    box({0, 0, z}, 32 * 3, 1);
            }
            box({0, 0, -12}, 32 * 3, 1);
            box({0, 0, -.5f}, 5 * 3, 1);
            return;
        }
        // Cross a dispatch boundary and exercise all planes under translation.
        for (int x = -4; x <= 4; ++x)
            for (int y = -4; y <= 4; ++y)
                box({.4f * x, .4f * y, .5f}, stride, mixed && ((x + 2 * y) % 3 == 0));
        box({0, 0, -.2f});
        box({0, 0, 0});
        box({0, 0, 1});
        box({0, 0, 1.5f}, stride, mixed);
        box({1, 0, .5f});
        box({0, 0, .5f}, 3); // partial last cluster
    }
};

// With solid flags, material zero forms the solid part and the commands of
// every other cluster must land in the masked part.
void run(TestContext &ctx, const std::vector<uint32_t> &code, const Batch &batch, bool compact,
         bool primitiveBase, std::vector<uint8_t> solid = {}) {
    vera::Culler pass(ctx.gpu, *ctx.device, code, batch.vertices, batch.indices, compact, primitiveBase, {},
                      batch.materials, solid);
    const auto clusters = pass.clusters();
    expect(clusters == batch.boxes.size() && pass.compact() == compact, "bad cluster configuration");
    const bool split = !solid.empty();
    const auto isSolid = [&](const Box &b) { return b.material < solid.size() && solid[b.material]; };
    const auto solidClusters = uint32_t(std::ranges::count_if(batch.boxes, isSolid));
    expect(pass.split() == split && pass.solidClusters() == solidClusters, "bad solid cluster count");
    auto bytes = (split ? 2 : 1) * sizeof(uint32_t) + clusters * sizeof(VkDrawIndexedIndirectCommand);
    vk::UniqueDeviceMemory memory;
    auto results = ctx.device->createBufferUnique({{}, bytes, vk::BufferUsageFlagBits::eTransferDst});
    memory =
        ctx.allocate(ctx.device->getBufferMemoryRequirements(*results),
                     vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);
    ctx.device->bindBufferMemory(*results, *memory, 0);
    auto *data = static_cast<const uint32_t *>(ctx.device->mapMemory(*memory, 0, bytes));
    const glm::mat4 identity(1);
    const std::array ordinary = {identity,
                                 glm::translate(identity, glm::vec3(-.33f, .14f, -.41f)),
                                 glm::scale(glm::translate(identity, glm::vec3(0, 0, .5f)), glm::vec3(.1f)),
                                 glm::translate(identity, glm::vec3(88, 0, 0)), // empty, slot reused
                                 glm::perspectiveRH_ZO(1.2f, 1.4f, .02f, 300.f) *
                                     glm::lookAtRH(glm::vec3(2, 1, 1), glm::vec3(0), glm::vec3(0, 1, 0)),
                                 identity};
    const auto full = glm::perspectiveRH_ZO(1.2f, 1.4f, .06f, 300.f);
    const auto empty = glm::translate(full, glm::vec3(88, 0, 0));
    // Reuse slots with full-to-empty, partial-to-full and empty-to-full transitions.
    const std::array ordered = {full, glm::translate(full, glm::vec3(2, 0, 0)), empty, empty, full, full};
    const auto &matrices = batch.materials.empty() ? ordinary : ordered;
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
        if (!compact)
            expect(data[0] == 0, "unexpected count");
        std::vector<bool> actual(clusters);
        // The first part holds every cluster unless the pass separates classes.
        const uint32_t front = split ? solidClusters : clusters;
        for (const bool masked : {false, true}) {
            if (masked && !split)
                break;
            const uint32_t start = masked ? front : 0, capacity = masked ? clusters - front : front;
            const uint32_t n = !compact ? capacity : masked ? data[1 + 5 * clusters] : data[0];
            expect(n <= capacity, "append overflow");
            float lastDepth = 0;
            size_t lastKey = 0;
            for (uint32_t i = start; i < start + n; ++i) {
                VkDrawIndexedIndirectCommand draw;
                std::memcpy(&draw, data + 1 + 5 * i, sizeof(draw));
                auto box = std::ranges::lower_bound(batch.boxes, draw.firstIndex, {}, &Box::first);
                expect(box != batch.boxes.end() && box->first == draw.firstIndex, "bad cluster offset");
                const auto key = size_t(box - batch.boxes.begin());
                expect(!split || isSolid(*box) != masked, "command in the wrong part");
                expect(!actual[key] && (compact || split || key == i), "duplicate or reordered command");
                expect(compact || i == start || key > lastKey, "fixed commands left their source order");
                lastKey = key;
                expect(draw.instanceCount <= 1 && (!compact || draw.instanceCount == 1),
                       "incorrect instance count");
                expect(draw.vertexOffset == 0, "bad vertex offset");
                expect(draw.firstInstance == (primitiveBase ? draw.firstIndex / 3u : 0u),
                       "bad primitive base");
                expect(draw.indexCount == box->count, "bad index count");
                if (!batch.materials.empty()) {
                    const float depth = -box->high.z;
                    expect(depth >= lastDepth, "clusters not in front-to-back order");
                    lastDepth = depth;
                }
                actual[key] = draw.instanceCount != 0;
            }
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
    run(ctx, code, Batch(true), true, true);
    // Separate solid and masked parts, ordered and unordered, including the
    // cases where one part is empty.
    run(ctx, code, Batch(true), true, true, {1, 0});
    run(ctx, code, Batch(true), true, true, {0, 0});
    // Depth-only passes use the same near-first order without primitive IDs.
    run(ctx, code, Batch(true), true, false);
    run(ctx, code, Batch(true), true, false, {1, 0});
    const Batch mixed(false, true);
    for (bool primitiveBase : {false, true})
        for (bool compact : {false, true}) {
            run(ctx, code, mixed, compact, primitiveBase, {1, 0});
            run(ctx, code, mixed, compact, primitiveBase, {1, 1});
            run(ctx, code, mixed, compact, primitiveBase, {0, 0, 1});
        }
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
