// Isolate the ray filter from sampling, exposure and temporal reconstruction.
#include "vulkan_fixture.hpp"
#include <array>
#include <cstddef>
#include <cstring>
#include <glm/packing.hpp>

using namespace vera_test;
namespace {
constexpr uint32_t width = 73, height = 9, pixels = width * height;
constexpr vk::Extent3D extent(width, height, 1);
constexpr auto aspect = vk::ImageAspectFlagBits::eColor;
constexpr vk::ImageSubresourceRange range(aspect, 0, 1, 0, 1);
using Layout = vk::ImageLayout;
using Access = vk::AccessFlagBits;
using Color = std::array<uint32_t, 2>;
using Guide = std::array<uint32_t, 4>;
struct Fixture {
    std::array<Guide, pixels> guides;
    std::array<Color, pixels> colors;
};

struct Storage {
    vk::UniqueDeviceMemory memory;
    vk::UniqueImage image;
    vk::UniqueImageView view;
    vk::BufferImageCopy copy;
    Storage(TestContext &ctx, vk::Format format, size_t offset)
        : copy(offset, 0, 0, {aspect, 0, 0, 1}, {}, extent) {
        using U = vk::ImageUsageFlagBits;
        image = ctx.device->createImageUnique({{},
                                               vk::ImageType::e2D,
                                               format,
                                               extent,
                                               1,
                                               1,
                                               vk::SampleCountFlagBits::e1,
                                               vk::ImageTiling::eOptimal,
                                               U::eStorage | U::eTransferDst | U::eTransferSrc});
        memory = ctx.allocate(ctx.device->getImageMemoryRequirements(*image),
                              vk::MemoryPropertyFlagBits::eDeviceLocal);
        ctx.device->bindImageMemory(*image, *memory, 0);
        view = ctx.device->createImageViewUnique({{}, *image, vk::ImageViewType::e2D, format, {}, range});
    }
    void barrier(vk::CommandBuffer cmd, Layout from, Layout to, vk::AccessFlags src, vk::AccessFlags dst) {
        vk::ImageMemoryBarrier b(src, dst, from, to, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, *image,
                                 range);
        cmd.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands, vk::PipelineStageFlagBits::eAllCommands,
                            {}, {}, {}, b);
    }
};
} // namespace

int main(int argc, char **argv) try {
    expect(argc == 2, "usage: denoise-test denoise.spv");
    auto code = shader(argv[1]);
    TestContext ctx;
    auto &device = *ctx.device;
    Storage color(ctx, vk::Format::eR16G16B16A16Sfloat, offsetof(Fixture, colors));
    Storage guide(ctx, vk::Format::eR32G32B32A32Uint, offsetof(Fixture, guides));
    constexpr auto type = vk::DescriptorType::eStorageImage;
    constexpr auto stage = vk::ShaderStageFlagBits::eCompute;
    std::array<vk::DescriptorSetLayoutBinding, 2> bindings{{{17, type, 1, stage}, {28, type, 1, stage}}};
    auto setLayout = device.createDescriptorSetLayoutUnique({{}, bindings});
    auto layout = device.createPipelineLayoutUnique({{}, *setLayout});
    vk::DescriptorPoolSize size(type, 2);
    auto pool = device.createDescriptorPoolUnique({{}, 1, size});
    auto set = device.allocateDescriptorSets({*pool, *setLayout}).front();
    vk::DescriptorImageInfo target({}, *color.view, Layout::eGeneral),
        input({}, *guide.view, Layout::eGeneral);
    std::array<vk::WriteDescriptorSet, 2> writes{
        {{set, 17, 0, 1, type, &target}, {set, 28, 0, 1, type, &input}}};
    device.updateDescriptorSets(writes, {});
    auto module = device.createShaderModuleUnique({{}, code});
    auto pipe = device.createComputePipelineUnique({}, {{}, {{}, stage, *module, "csFull"}, *layout}).value;

    // Isolated samples on one plane, with the same bright ray except
    // where the extra energy is emission and the ray signal stays constant.
    constexpr uint32_t spike = 4 * width + 4, emission = spike + 8, material = emission + 8,
                       depth = material + 8, normal = depth + 8, reactive = normal + 8,
                       invalid = reactive + 8, hole = invalid + 8, line = hole + 8;
    auto half = [](float a, float b) { return glm::packHalf2x16({a, b}); };
    Fixture data;
    data.guides.fill({half(.125f, .125f), half(.125f, 5), 0x18080u, 0x00ffffffu});
    data.colors.fill({half(.125f, .125f), half(.125f, 30)});
    for (auto i : {spike, emission, material, depth, normal, reactive, invalid}) {
        data.colors[i] = {half(1, 1), half(1, i == reactive ? 31 : 30)};
        if (i != emission)
            data.guides[i] = {half(1, 1), half(1, 5), 0x18080u, 0x00ffffffu};
    }
    data.guides[material][2] = 0x28080u;
    data.guides[depth][1] = half(1, 20);
    data.guides[normal][2] = 0x1ffffu; // octahedral -Z
    data.guides[invalid] = {};
    // A missing stochastic contribution and a continuous thin shadow look
    // identical at the center. Only the first should borrow the surrounding light.
    auto dark = [&](uint32_t i) {
        data.colors[i] = {half(0, 0), half(0, 30)};
        data.guides[i] = {half(0, 0), half(0, 5), 0x18080u, 0x00ffffffu};
    };
    dark(hole);
    for (uint32_t y = 0; y < height; ++y)
        dark(y * width + line % width);

    vk::UniqueDeviceMemory memory;
    auto staging = device.createBufferUnique(
        {{}, sizeof(data), vk::BufferUsageFlagBits::eTransferSrc | vk::BufferUsageFlagBits::eTransferDst});
    memory =
        ctx.allocate(device.getBufferMemoryRequirements(*staging),
                     vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);
    device.bindBufferMemory(*staging, *memory, 0);
    auto *mapped = device.mapMemory(*memory, 0, sizeof(data));
    std::memcpy(mapped, &data, sizeof(data));
    auto cmd = *ctx.cmd;
    cmd.begin({vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
    for (auto *surface : {&color, &guide}) {
        surface->barrier(cmd, Layout::eUndefined, Layout::eTransferDstOptimal, {}, Access::eTransferWrite);
        cmd.copyBufferToImage(*staging, *surface->image, Layout::eTransferDstOptimal, surface->copy);
        surface->barrier(cmd, Layout::eTransferDstOptimal, Layout::eGeneral, Access::eTransferWrite,
                         Access::eShaderRead | Access::eShaderWrite);
    }
    cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *pipe);
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *layout, 0, set, {});
    cmd.dispatch((width + 7) / 8, (height + 7) / 8, 1);
    color.barrier(cmd, Layout::eGeneral, Layout::eTransferSrcOptimal, Access::eShaderWrite,
                  Access::eTransferRead);
    cmd.copyImageToBuffer(*color.image, Layout::eTransferSrcOptimal, *staging, color.copy);
    cmd.end();
    vk::SubmitInfo submit;
    submit.setCommandBuffers(cmd);
    ctx.queue.submit(submit);
    ctx.queue.waitIdle();
    Fixture output;
    std::memcpy(&output, mapped, sizeof(output));
    device.unmapMemory(*memory);
    auto rg = glm::unpackHalf2x16(output.colors[spike][0]);
    auto ba = glm::unpackHalf2x16(output.colors[spike][1]);
    for (float c : {rg.x, rg.y, ba.x})
        expect(c >= .124f && c < .99f, "ray spike not attenuated or darkened below surrounding illumination");
    expect(ba.y == 30, "filter changed KRU confidence");
    auto preserved = [&](uint32_t i) { return output.colors[i] == data.colors[i]; };
    expect(preserved(emission), "ray filter blurred independent emission");
    expect(preserved(material), "ray filter crossed material boundary");
    expect(preserved(depth), "ray filter crossed depth boundary");
    expect(preserved(normal), "ray filter crossed normal boundary");
    expect(preserved(reactive), "ray filter modified fully reactive sample");
    expect(preserved(invalid), "ray filter modified sample without guide data");
    auto filled = glm::unpackHalf2x16(output.colors[hole][1]);
    expect(filled.x > .08f && filled.x <= .126f && filled.y == 30, "isolated dark ray missed its fill");
    expect(glm::unpackHalf2x16(output.colors[line][1]).x < .01f, "filter filled a thin shadow");
    expect(preserved(pixels - 1), "ray filter changed a constant image corner");
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
