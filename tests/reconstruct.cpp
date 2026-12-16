// Deterministic offscreen test. Optional --time isolates GPU dispatch cost.
// Use the renderer benchmark for whole-frame throughput.
#include "reconstruct.hpp"
#include "vulkan_fixture.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <glm/packing.hpp>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <vector>

using namespace vera_test;
namespace {
struct Image {
    vk::UniqueDeviceMemory memory;
    vk::UniqueImage image;
    vk::UniqueImageView view;
    vk::ImageSubresourceRange sub;
    vk::BufferImageCopy copy;
    Image(TestContext &c, vk::Extent2D e, vk::Format format, vk::ImageUsageFlags usage) {
        vk::Extent3D extent(e.width, e.height, 1);
        auto aspect = format == vk::Format::eD32Sfloat ? vk::ImageAspectFlagBits::eDepth
                                                       : vk::ImageAspectFlagBits::eColor;
        sub = vk::ImageSubresourceRange(aspect, 0, 1, 0, 1);
        copy = vk::BufferImageCopy(0, 0, 0, {aspect, 0, 0, 1}, {}, extent);
        image = c.device->createImageUnique({{},
                                             vk::ImageType::e2D,
                                             format,
                                             extent,
                                             1,
                                             1,
                                             vk::SampleCountFlagBits::e1,
                                             vk::ImageTiling::eOptimal,
                                             usage});
        memory = c.allocate(c.device->getImageMemoryRequirements(*image),
                            vk::MemoryPropertyFlagBits::eDeviceLocal);
        c.device->bindImageMemory(*image, *memory, 0);
        view = c.device->createImageViewUnique({{}, *image, vk::ImageViewType::e2D, format, {}, sub});
    }
    void barrier(vk::CommandBuffer cmd, vk::ImageLayout old, vk::ImageLayout next) {
        using SF = vk::PipelineStageFlagBits;
        using AF = vk::AccessFlagBits;
        vk::ImageMemoryBarrier barrier(AF::eMemoryWrite, AF::eMemoryWrite | AF::eMemoryRead, old, next,
                                       VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, *image, sub);
        cmd.pipelineBarrier(SF::eAllCommands, SF::eAllCommands, {}, {}, {}, barrier);
    }
};

// Invert the display curve to put the grayscale fixtures in scene-linear
// RGBA16F. The stripe exceeds 1 in HDR. Alpha zero means clean, stable input.
glm::uvec2 gray(float byte, float signals = 0.f) {
    const float mapped = std::pow(byte / 255.f, 2.2f);
    const float value = mapped / (1.f - mapped);
    return {glm::packHalf2x16({value, value}), glm::packHalf2x16({value, signals})};
}

enum class Sequence { patterns, pan, timing };

void run(TestContext &ctx, const std::vector<uint32_t> &code, vk::Extent2D in, vk::Extent2D out,
         unsigned preset, bool jitter, Sequence sequence = Sequence::patterns) {
    const bool time = sequence == Sequence::timing;
    const bool pan = sequence == Sequence::pan;
    using U = vk::ImageUsageFlagBits;
    using L = vk::ImageLayout;
    Image color(ctx, in, vk::Format::eR16G16B16A16Sfloat, U::eSampled | U::eTransferDst);
    Image depth(ctx, in, vk::Format::eD32Sfloat, U::eSampled | U::eTransferDst);
    Image result(ctx, out, vk::Format::eR8G8B8A8Unorm, U::eStorage | U::eTransferSrc);
    const bool translateTest = !time && preset == 3 && !jitter;
    std::optional<Image> motion;
    if (translateTest)
        motion.emplace(ctx, in, vk::Format::eR32G32B32A32Sfloat, U::eSampled | U::eTransferDst);
    vera::Reconstruct pass(ctx.gpu, *ctx.device, in, out, code);
    const size_t pixels = size_t(out.width) * out.height;
    const size_t sourcePixels = size_t(in.width) * in.height;
    const auto depthOffset = sourcePixels * sizeof(glm::uvec2);
    const auto bytes =
        std::max(pixels * sizeof(uint32_t), depthOffset + (pan ? sourcePixels * sizeof(float) : 0));
    vk::UniqueDeviceMemory stagingMemory;
    auto staging = ctx.device->createBufferUnique(
        {{}, bytes, vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eTransferSrc});
    stagingMemory =
        ctx.allocate(ctx.device->getBufferMemoryRequirements(*staging),
                     vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);
    ctx.device->bindBufferMemory(*staging, *stagingMemory, 0);
    auto *mapped = ctx.device->mapMemory(*stagingMemory, 0, bytes);
    auto *input = static_cast<glm::uvec2 *>(mapped);
    auto *data = static_cast<uint32_t *>(mapped);
    auto cmd = *ctx.cmd;
    std::vector<double> durations;
    // A translation test distinguishes correct clip-space reprojection from
    // accidental transposition. At the centre (0,0), a transposed translation
    // would reuse the prior sample. The true transform is outside the view.
    uint32_t reference = 0;
    constexpr unsigned shift = 6; // camera translation in input pixels
    if (pan)
        expect((shift * out.width) % in.width == 0, "pan must land on an exact output texel");
    const unsigned frames = time ? 120u : translateTest ? 18u : pan ? 10u : 6u;
    for (unsigned f = 0; f < frames; ++f) {
        cmd.begin({vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        const bool objectTest = translateTest && f >= 10;
        if (!time || !f) {
            if (pan) {
                // Five pairs with the same translation. A slightly darker
                // patch of noisy history moves right to the output centre.
                std::fill_n(input, sourcePixels, gray(118, 30));
                if (f % 2 == 0)
                    for (unsigned y = 0; y < in.height; ++y)
                        std::fill_n(input + y * in.width + in.width / 2 - shift - 2, 5, gray(106, 30));
            } else if (objectTest) {
                // Four two-frame cases. With valid object motion, only the
                // sample at (-4,+2) relative to the centre is darker. With
                // W<0, neither the object nor camera history may contribute.
                std::fill_n(input, sourcePixels, gray(118));
                const auto center = in.height / 2 * in.width + in.width / 2;
                if (f % 2 == 0) {
                    if (f != 14)
                        input[center + 2 * in.width - 4] = gray(112);
                    if (f == 12 || f == 14)
                        input[center] = gray(112);
                }
                // Repeat the same motion on either side. Noise should raise
                // history trust, while full reactivity should reduce it.
                if (f == 10) {
                    const auto old = center + 2 * in.width - 4;
                    input[old - 10] = input[old + 10] = gray(112);
                } else if (f == 11) {
                    input[center - 10] = gray(118, 30);
                    input[center + 10] = gray(118, 31);
                }
                const float mode = f == 13 ? -1.f : f == 15 ? 0.f : 1.f;
                const std::array vector{-4.f / float(in.width), 2.f / float(in.height), f == 17 ? .5f : .75f,
                                        mode};
                motion->barrier(cmd, L::eUndefined, L::eTransferDstOptimal);
                cmd.clearColorImage(*motion->image, L::eTransferDstOptimal, vk::ClearColorValue(vector),
                                    motion->sub);
                motion->barrier(cmd, L::eTransferDstOptimal, L::eShaderReadOnlyOptimal);
            } else {
                std::fill_n(input, sourcePixels, gray(f == 7 || f == 9 ? 118 : 112));
                // An isolated thin stripe changes color on a newly exposed surface.
                unsigned stripe = (f == 1 || f == 2) ? in.width / 2 : in.width / 3;
                for (unsigned y = 0; y < in.height; ++y)
                    input[stripe + y * in.width] = gray(240);
            }
            color.barrier(cmd, L::eUndefined, L::eTransferDstOptimal);
            depth.barrier(cmd, L::eUndefined, L::eTransferDstOptimal);
            cmd.copyBufferToImage(*staging, *color.image, L::eTransferDstOptimal, color.copy);
            if (pan) {
                // First a plain pan, a reveal, then a cut. In the last two
                // pairs the old foreground is still visible one texel away.
                auto *z = reinterpret_cast<float *>(input + sourcePixels);
                std::fill_n(z, sourcePixels, f == 2 || f == 6 || f == 8 ? .5f : .75f);
                if (f == 7 || f == 9)
                    z[in.height / 2 * in.width + in.width / 2 + 1] = .5f;
                auto region = depth.copy;
                region.bufferOffset = depthOffset;
                cmd.copyBufferToImage(*staging, *depth.image, L::eTransferDstOptimal, region);
            } else {
                cmd.clearDepthStencilImage(*depth.image, L::eTransferDstOptimal,
                                           {f == 1 || f == 11 ? .5f : .75f, 0}, depth.sub);
            }
            color.barrier(cmd, L::eTransferDstOptimal, L::eShaderReadOnlyOptimal);
            depth.barrier(cmd, L::eTransferDstOptimal, L::eShaderReadOnlyOptimal);
            result.barrier(cmd, L::eUndefined, L::eGeneral);
        }
        if (time) {
            cmd.resetQueryPool(*ctx.stamps, 0, 2);
            cmd.writeTimestamp(vk::PipelineStageFlagBits::eTopOfPipe, *ctx.stamps, 0);
        }
        glm::mat4 previous(1), currentVP(1);
        if (pan && f % 2) {
            currentVP[3][0] = 2.f * shift / float(in.width);
            if (f == 9) {
                // Identical reprojection at Z=.75, but two input pixels
                // of relative motion at Z=.5. A depth match alone is unsafe.
                previous[2][0] = 16.f / float(in.width);
                previous[3][0] = -.75f * previous[2][0];
            }
        } else if (f == 9 && !time)
            previous[3][0] = 3.f;
        const bool reset =
            pan ? f % 2 == 0 || f == 5 : !time && (f == 3 || (translateTest && f >= 6 && f % 2 == 0));
        // Repeat the same two jitter phases so only depth and reset differ.
        pass.record(cmd, f % 3, *color.view, *depth.view, *result.view, previous, currentVP, pan ? f % 2 : f,
                    preset, reset, jitter, objectTest ? VkImageView(*motion->view) : VK_NULL_HANDLE);
        if (time) {
            cmd.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, *ctx.stamps, 1);
        } else {
            result.barrier(cmd, L::eGeneral, L::eTransferSrcOptimal);
            cmd.copyImageToBuffer(*result.image, L::eTransferSrcOptimal, *staging, result.copy);
        }
        cmd.end();
        vk::SubmitInfo submit;
        submit.setCommandBuffers(cmd);
        ctx.queue.submit(submit);
        ctx.queue.waitIdle();
        if (time) {
            auto stamps = ctx.device
                              ->getQueryPoolResults<uint64_t>(*ctx.stamps, 0, 2, 16, 8,
                                                              vk::QueryResultFlagBits::e64 |
                                                                  vk::QueryResultFlagBits::eWait)
                              .value;
            if (f >= 20)
                durations.push_back(double(stamps[1] - stamps[0]) * ctx.period * 1e-6);
        } else {
            const uint32_t row = out.height / 2 * out.width;
            if (pan) {
                if (f % 2) {
                    const auto x = out.width / 2;
                    const auto oldX = x - shift * out.width / in.width;
                    const auto current = data[row + x] & 255u;
                    expect((data[row + oldX] & 255u) == 118, "trail at pre-pan position");
                    if (f == 1)
                        expect(current < 118, "jittered camera pan ignored translated history");
                    else if (f == 7)
                        expect(current < 118, "pan lost subpixel coverage with matching nearby depth");
                    else if (f == 9)
                        expect(current == 118, "reused foreground across large parallax");
                    else
                        expect(current == 118,
                               f == 3 ? "stale history behind occluder" : "stale history after pan cut");
                }
                continue;
            }
            if (f == 7 || f == 9 || objectTest) {
                auto center = data[row + out.width / 2] & 255u;
                if (f == 7)
                    expect(center > 112 && center < 118, "compatible history ignored");
                if (f == 9)
                    expect(center == 118, "offscreen history not rejected");
                if (f == 11) {
                    expect(center > 112 && center < 118, "moving object UV or previous depth ignored");
                    auto noisy = data[row + out.width / 2 - 10] & 255u;
                    auto reactive = data[row + out.width / 2 + 10] & 255u;
                    expect(noisy < center && reactive > noisy, "reconstruction confidence signals ignored");
                }
                if (f == 13)
                    expect(center == 118, "invalid object history not rejected");
                if (f == 15)
                    expect(center > 112 && center < 118, "camera fallback ignored with motion bound");
                if (f == 17)
                    expect(center == 118, "incompatible object depth accepted");
                continue;
            }
            expect(data[0] == 0xff707070u && data[pixels - 1] == 0xff707070u, "edge clamp / constant failed");
            auto begin = data + row;
            expect(*std::max_element(begin, begin + out.width) > 0xff929292u, "thin line lost");
            unsigned x = static_cast<unsigned>((in.width / 3 + .5) * out.width / in.width);
            if (f == 0)
                reference = begin[x];
            if (f == 1 || f == 2)
                expect(begin[x] == 0xff707070u, "stale history at disocclusion");
            if (f == 3 && !jitter)
                expect(reference == begin[x], "camera-cut reset failed");
        }
    }
    ctx.device->unmapMemory(*stagingMemory);
    if (time) {
        std::sort(durations.begin(), durations.end());
        std::cout << in.width << "x" << in.height << ",preset=" << preset << ",jitter=" << jitter
                  << ",gpu_ms_median=" << durations[49] << ",gpu_ms_p99=" << durations[98] << '\n';
    }
}
} // namespace

int main(int argc, char **argv) try {
    expect(argc == 2 || (argc == 3 && std::string(argv[2]) == "--time"),
           "usage: reconstruct-test reconstruct.spv [--time]");
    auto code = shader(argv[1]);
    TestContext ctx;
    for (unsigned mode = 0; mode < 4; ++mode)
        for (bool jitter : {false, true}) {
            if (mode == 3) {
                run(ctx, code, {41, 23}, {41, 23}, mode, jitter);
            } else {
                for (unsigned scale : {75u, 50u, 25u})
                    run(ctx, code, {89 * scale / 100, 55 * scale / 100}, {89, 55}, mode, jitter);
            }
        }
    // Performance, Balanced, Quality and Native AA with the same two Halton
    // phases. Six input texels map to exactly 18, 12, 8 and 6 output texels.
    run(ctx, code, {41, 23}, {123, 69}, 0, true, Sequence::pan);
    run(ctx, code, {41, 23}, {82, 46}, 1, true, Sequence::pan);
    run(ctx, code, {42, 24}, {56, 32}, 2, true, Sequence::pan);
    run(ctx, code, {41, 23}, {41, 23}, 3, true, Sequence::pan);
    std::cout << "reconstruction checks passed\n";
    if (argc == 3) {
        expect(bool(ctx.stamps), "64-bit timestamps unavailable");
        for (unsigned mode = 0; mode < 4; ++mode)
            for (bool jitter : {false, true})
                run(ctx, code, mode == 3 ? vk::Extent2D(3440, 1440) : vk::Extent2D(1720, 720), {3440, 1440},
                    mode, jitter, Sequence::timing);
    }
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
