#include <vera/vera.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {
constexpr uint32_t width = 257, height = 137, pixels = width * height;
constexpr uint64_t history = pixels * 2ull * 32;
constexpr uint64_t fastHistory = ((width + 1) / 2) * ((height + 1) / 2) * 2ull * 32;
using Image = std::vector<uint32_t>;
struct Sequence {
    std::array<Image, 8> images;
    uint64_t bytes{};
    VeraFullRateGI mode{};
};
struct Unsupported {};
void check(bool ok, const char *msg) {
    if (!ok)
        throw std::runtime_error(msg);
}

Sequence run(VeraConfig cfg) {
    std::unique_ptr<Vera, decltype(&vera_destroy)> renderer(vera_create(&cfg), vera_destroy);
    if (!renderer) {
        for (const char *msg : {"ray quer", "Vulkan 1.4 is required", "VK_EXT_mesh_shader",
                                "missing required device features", "GPU index unavailable"})
            if (std::strstr(vera_error(), msg))
                throw Unsupported{};
        throw std::runtime_error(vera_error());
    }
    auto *raw = renderer.get();
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(vera_backend(raw).physical, &props);
    if (props.vendorID != 0x10de || props.limits.maxPerStageDescriptorStorageBuffers < 7 ||
        props.limits.maxDescriptorSetStorageBuffers < 7)
        throw Unsupported{};
    auto f = vera_default_frame();
    f.work = VERA_WORLD;
    f.manual_camera = f.capture = 1;
    f.eye[1] = 2;
    f.eye[2] = 5;
    f.target[1] = 1;
    Sequence result;
    result.mode = vera_full_rate_gi(raw);
    for (size_t i = 0; i < result.images.size(); ++i) {
        f.camera_cut = i == 0 || i == 3;
        f.eye[0] = i < 3 ? -.2f : .2f;
        f.effects = i == 5 ? 7 : 15;
        VeraTicket t{};
        VeraMetrics m{};
        auto &image = result.images[i];
        image.resize(pixels);
        if (!vera_render(raw, &f, &t) || !vera_wait(raw, t.value, &m) ||
            !vera_read(raw, t.value, image.data(), nullptr, pixels))
            throw std::runtime_error(vera_error());
        check(!m.upload_failures && !m.missing_pages && m.ray_bytes, "incomplete resident RT scene");
        if (i == 0)
            result.bytes = m.vram_bytes;
        check(result.bytes == m.vram_bytes, "reservoir allocation changed during replay");
    }
    check(!vera_validation_errors(raw), "validation errors");
    return result;
}

// Count changes outside a one-code RGB rounding tolerance.
int changed(const Image &a, const Image &b) {
    int count = 0;
    for (size_t i = 0; i < pixels; ++i)
        for (int shift : {0, 8, 16}) {
            int delta = int((a[i] >> shift) & 255) - int((b[i] >> shift) & 255);
            if (std::abs(delta) > 1) {
                ++count;
                break;
            }
        }
    return count;
}
} // namespace

int main(int argc, char **argv) try {
    check(argc == 2, "expected the generated room pack");
    auto cfg = vera_default_config();
    cfg.scene = argv[1];
    cfg.width = width;
    cfg.height = height;
    cfg.flags = VERA_DAYLIGHT | VERA_COMPACT | VERA_DEFERRED | VERA_RESIDENT | VERA_ENABLE_RT;
    if (std::getenv("VERA_TEST_VALIDATE"))
        cfg.flags |= VERA_VALIDATE;
    // Isolate GI reuse from the final temporal color filter.
    const auto shared = run(cfg);
    check(shared.mode == VERA_GI_SHARED, "expected shared GI by default");
    auto test = [&](VeraFlags flag, VeraFullRateGI expected, uint64_t bytes) {
        auto variant = cfg;
        variant.flags |= flag;
        const auto reuse = run(variant);
        check(reuse.mode == expected, "unexpected ReSTIR mode");
        check(reuse.bytes == shared.bytes + bytes, "incorrect GI reservoir size");
        variant.vram_bytes = shared.bytes + bytes - 1;
        const auto fallback = run(variant);
        check(fallback.mode == VERA_GI_SHARED, "expected shared GI fallback");
        check(fallback.bytes == shared.bytes, "reservoirs exceeded budget");
        for (size_t i = 0; i < shared.images.size(); ++i) {
            check(changed(shared.images[i], fallback.images[i]) == 0, "fallback differs from shared GI");
            int n = changed(shared.images[i], reuse.images[i]);
            if (i == 0 || i == 3 || i == 5 || i == 6)
                check(n == 0, "unexpected reuse on reset or partial frame");
            else
                check(n > 100, "no meaningful GI reuse");
        }
        variant.flags |= VERA_INDEPENDENT_AO;
        std::unique_ptr<Vera, decltype(&vera_destroy)> conflict(vera_create(&variant), vera_destroy);
        check(!conflict && std::strstr(vera_error(), "conflicting"), "conflicting GI modes accepted");
    };
    test(VERA_RESTIR_GI, VERA_GI_RESTIR, history);
    test(VERA_RESTIR_FAST, VERA_GI_FAST, fastHistory);
    return 0;
} catch (const Unsupported &) {
    return 77;
} catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
