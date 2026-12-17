// GPU deform output must match the CPU reference for skinning and morphs.
#include "pose.hpp"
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

struct TestInput {
    float position[3], normal[3], uv[2];
    uint32_t material{};
    uint32_t joints[4]{};
    float weights[4]{};
    uint32_t morphStart{}, morphCount{}, jointBase{}, targetBase{};
};
struct TestMorph {
    uint32_t target{};
    float position[3]{}, normal[3]{};
};
static_assert(sizeof(TestInput) == 84);
static_assert(sizeof(TestMorph) == 28);

struct MappedBuffer {
    vk::UniqueBuffer buffer;
    vk::UniqueDeviceMemory memory;
    void *mapped{};
    vk::DeviceSize bytes{};
    MappedBuffer(TestContext &ctx, vk::DeviceSize n) : bytes(std::max<vk::DeviceSize>(n, 16)) {
        buffer = ctx.device->createBufferUnique(
            {{}, bytes, vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eTransferSrc});
        memory = ctx.allocate(ctx.device->getBufferMemoryRequirements(*buffer),
                              vk::MemoryPropertyFlagBits::eHostVisible |
                                  vk::MemoryPropertyFlagBits::eHostCoherent);
        ctx.device->bindBufferMemory(*buffer, *memory, 0);
        mapped = ctx.device->mapMemory(*memory, 0, bytes);
    }
};

Mat identity() {
    Mat m{};
    m[0] = m[5] = m[10] = m[15] = 1.f;
    return m;
}
Mat translate(float x, float y, float z) {
    Mat m = identity();
    m[3] = x;
    m[7] = y;
    m[11] = z;
    return m;
}
Mat rotateZ(float degrees) {
    const float a = degrees * 3.14159265358979323846f / 180.f;
    Mat m = identity();
    m[0] = std::cos(a);
    m[1] = std::sin(a);
    m[4] = -std::sin(a);
    m[5] = std::cos(a);
    return m;
}
Mat mul(const Mat &a, const Mat &b) {
    Mat m{};
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            for (int k = 0; k < 4; ++k)
                m[r * 4 + c] += a[r * 4 + k] * b[k * 4 + c];
    return m;
}
void expectNear(float got, float want, const char *what) {
    const float scale = std::max({1.f, std::fabs(got), std::fabs(want)});
    expect(std::fabs(got - want) <= 2e-4f * scale, what);
}

int main(int argc, char **argv) try {
    expect(argc == 2, "usage: deform-test deformCS.spv");
    auto code = shader(argv[1]);
    TestContext ctx;
    auto &device = *ctx.device;

    vera::assets::Actor actor;
    actor.vertices = {
        {{0, 0, 0}, {0, 0, 1}, {0, 0}, 0},   {{1, 0, 0}, {0, 0, 1}, {.25f, 0}, 0},
        {{2, 0, 0}, {0, 1, 0}, {.5f, 0}, 0}, {{0, 1, 0}, {1, 0, 0}, {.75f, 0}, 0},
        {{1, 1, 0}, {0, 0, 1}, {1, .5f}, 0},
    };
    actor.joints = {{{0, 0, 0, 0}}, {{0, 1, 0, 0}}, {{1, 0, 0, 0}}, {{0, 1, 0, 0}}, {{1, 1, 0, 0}}};
    actor.weights = {
        {{1, 0, 0, 0}}, {{.5f, .5f, 0, 0}}, {{0, 1, 0, 0}}, {{.25f, .75f, 0, 0}}, {{.6f, .4f, 0, 0}}};
    actor.joint_nodes = {0, 1};
    actor.targets.resize(2);
    actor.targets[0].vertices = {0, 2};
    actor.targets[0].position_delta = {.2f, 0, 0, 0, .3f, 0};
    actor.targets[0].normal_delta = {0, 0, .5f, .4f, 0, 0};
    actor.targets[1].vertices = {1, 3, 4};
    actor.targets[1].position_delta = {0, .5f, 0, .1f, .1f, 0, 0, 0, .6f};
    actor.targets[1].normal_delta = {0, .2f, 0, 0, 0, .8f, 0, .5f, 0};
    actor.default_weights = {.25f, .5f};

    const std::size_t n = actor.vertices.size();
    std::vector<TestInput> inputs(n);
    std::vector<TestMorph> morph;
    for (std::size_t i = 0; i < n; ++i) {
        auto &in = inputs[i];
        std::memcpy(in.position, actor.vertices[i].position, 12);
        std::memcpy(in.normal, actor.vertices[i].normal, 12);
        std::memcpy(in.uv, actor.vertices[i].uv, 8);
        in.material = 0x80000000u;
        for (int k = 0; k < 4; ++k) {
            in.joints[k] = actor.joints[i][k];
            in.weights[k] = actor.weights[i][k];
        }
        in.morphStart = uint32_t(morph.size());
        for (std::size_t t = 0; t < actor.targets.size(); ++t) {
            const auto &target = actor.targets[t];
            for (std::size_t k = 0; k < target.vertices.size(); ++k) {
                if (target.vertices[k] != i)
                    continue;
                TestMorph e{};
                e.target = uint32_t(t);
                for (int c = 0; c < 3; ++c) {
                    e.position[c] = target.position_delta[k * 3 + c];
                    e.normal[c] = target.normal_delta[k * 3 + c];
                }
                morph.push_back(e);
            }
        }
        in.morphCount = uint32_t(morph.size()) - in.morphStart;
    }
    const vk::DeviceSize poseBytes = 2 * 64 + actor.targets.size() * 4;

    MappedBuffer input(ctx, inputs.size() * sizeof(TestInput));
    MappedBuffer morphBuffer(ctx, morph.size() * sizeof(TestMorph));
    MappedBuffer pose(ctx, poseBytes);
    MappedBuffer output(ctx, n * sizeof(vera::assets::Vertex));
    std::memcpy(input.mapped, inputs.data(), inputs.size() * sizeof(TestInput));
    std::memcpy(morphBuffer.mapped, morph.data(), morph.size() * sizeof(TestMorph));

    constexpr auto type = vk::DescriptorType::eStorageBuffer;
    constexpr auto stage = vk::ShaderStageFlagBits::eCompute;
    std::array<vk::DescriptorSetLayoutBinding, 4> bindings{{
        {31, type, 1, stage, nullptr},
        {32, type, 1, stage, nullptr},
        {33, type, 1, stage, nullptr},
        {34, type, 1, stage, nullptr},
    }};
    auto setLayout = device.createDescriptorSetLayoutUnique({{}, bindings});
    vk::PushConstantRange range{stage, 0, 2 * sizeof(uint32_t)};
    auto layout = device.createPipelineLayoutUnique({{}, *setLayout, range});
    vk::DescriptorPoolSize size(type, 4);
    auto pool = device.createDescriptorPoolUnique({{}, 1, size});
    auto set = device.allocateDescriptorSets({*pool, *setLayout}).front();
    std::array<vk::DescriptorBufferInfo, 4> infos{{
        {*input.buffer, 0, input.bytes},
        {*morphBuffer.buffer, 0, morphBuffer.bytes},
        {*pose.buffer, 0, pose.bytes},
        {*output.buffer, 0, output.bytes},
    }};
    std::array<vk::WriteDescriptorSet, 4> writes{{
        {set, 31, 0, 1, type, nullptr, &infos[0], nullptr},
        {set, 32, 0, 1, type, nullptr, &infos[1], nullptr},
        {set, 33, 0, 1, type, nullptr, &infos[2], nullptr},
        {set, 34, 0, 1, type, nullptr, &infos[3], nullptr},
    }};
    device.updateDescriptorSets(writes, {});
    auto module = device.createShaderModuleUnique({{}, code});
    auto pipe = device.createComputePipelineUnique({}, {{}, {{}, stage, *module, "csDeform"}, *layout}).value;

    const std::array<std::pair<Mat, Mat>, 4> poses{{
        {identity(), translate(1, 0, 0)},
        {translate(.5f, -.25f, 0), mul(translate(1, 1, 0), rotateZ(90))},
        {mul(rotateZ(35), translate(0, 1, 0)), mul(translate(-1, 2, .5f), rotateZ(-60))},
        {translate(0, 0, 1), mul(rotateZ(180), translate(2, 0, 0))},
    }};
    const std::array<std::array<float, 2>, 4> weights{{{0, 0}, {.5f, .25f}, {.25f, .5f}, {1, .75f}}};
    auto cmd = *ctx.cmd;
    for (std::size_t p = 0; p < poses.size(); ++p) {
        std::memcpy(pose.mapped, poses[p].first.data(), 64);
        std::memcpy(static_cast<char *>(pose.mapped) + 64, poses[p].second.data(), 64);
        std::memcpy(static_cast<char *>(pose.mapped) + 128, weights[p].data(), 8);
        std::memset(output.mapped, 0, output.bytes);

        cmd.reset();
        cmd.begin({vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *pipe);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *layout, 0, set, {});
        std::array<uint32_t, 2> push{uint32_t(n), 2};
        vkCmdPushConstants(static_cast<VkCommandBuffer>(cmd), static_cast<VkPipelineLayout>(*layout),
                           VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), push.data());
        cmd.dispatch((uint32_t(n) + 63) / 64, 1, 1);
        vk::MemoryBarrier barrier(vk::AccessFlagBits::eShaderWrite, vk::AccessFlagBits::eHostRead);
        cmd.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader, vk::PipelineStageFlagBits::eHost, {},
                            barrier, {}, {});
        cmd.end();
        vk::SubmitInfo submit;
        submit.setCommandBuffers(cmd);
        ctx.queue.submit(submit);
        ctx.queue.waitIdle();

        vera::assets::Pose reference;
        reference.joints = {poses[p].first, poses[p].second};
        reference.weights.assign(weights[p].begin(), weights[p].end());
        std::vector<vera::assets::Vertex> expected;
        vera::assets::deform(actor, reference, expected);
        const auto *got = static_cast<const vera::assets::Vertex *>(output.mapped);
        for (std::size_t i = 0; i < n; ++i) {
            for (int c = 0; c < 3; ++c) {
                expectNear(got[i].position[c], expected[i].position[c], "GPU deform position mismatch");
                expectNear(got[i].normal[c], expected[i].normal[c], "GPU deform normal mismatch");
            }
            expectNear(got[i].uv[0], actor.vertices[i].uv[0], "GPU deform uv mismatch");
            expectNear(got[i].uv[1], actor.vertices[i].uv[1], "GPU deform uv mismatch");
        }
    }
    std::cout << "deform poses=" << poses.size() << " vertices=" << n << '\n';
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
