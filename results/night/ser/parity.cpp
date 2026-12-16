// Untimed matched RGB8 and depth readbacks. Run from the repository root.
// Build against the opt-in library so all three paths use the same executable.
#include <vera/vera.hpp>
#include "point_lights.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {
constexpr unsigned width = 3440, height = 1440, size = width * height;
struct Frame {
    std::vector<uint32_t> rgb = std::vector<uint32_t>(size);
    std::vector<float> depth = std::vector<float>(size);
};
struct Camera {
    const char *name;
    std::array<float, 3> eye, target;
    int frames;
    float travel;
};
constexpr Camera views[] = {
    {"canopy", {64, 4.5f, 44}, {73, 7, 38}, 32, 0},
    {"street", {14.6121f, 4.29315f, -41.8093f}, {11.4306f, 3.5987f, -32.3543f}, 32, 0},
    {"corner", {-12, 3.7f, 5}, {-2.2f, 3.5f, -1.3f}, 32, 0},
    {"pan", {-12, 3.7f, 5}, {-2.2f, 3.5f, -1.3f}, 48, .9f},
};
void compare(const Frame &a, const Frame &b, const char *name, int frame, const char *pair) {
    uint64_t absolute = 0, squared = 0, over2 = 0, over8 = 0, depth = 0, peak = 0;
    int64_t bias = 0;
    for (unsigned i = 0; i < size; ++i) {
        int largest = 0;
        for (int k : {0, 8, 16}) {
            int e = int((a.rgb[i] >> k) & 255) - int((b.rgb[i] >> k) & 255);
            absolute += std::abs(e);
            squared += e * e;
            bias += e;
            largest = std::max(largest, std::abs(e));
        }
        over2 += largest > 2;
        over8 += largest > 8;
        peak = std::max(peak, uint64_t(largest));
        depth += a.depth[i] != b.depth[i];
    }
    std::printf("%s,%d,%s,%u,%llu,%llu,%lld,%llu,%llu,%llu,%llu\n", name, frame, pair, size,
                (unsigned long long)absolute, (unsigned long long)squared, (long long)bias,
                (unsigned long long)over2, (unsigned long long)over8, (unsigned long long)peak,
                (unsigned long long)depth);
}
} // namespace
int main() try {
    auto cfg = vera_default_config();
    cfg.width = width;
    cfg.height = height;
    cfg.scene = "build/bistro/exterior.vera";
    cfg.flags = VERA_DAYLIGHT | VERA_RESIDENT | VERA_DEFERRED | VERA_COMPACT | VERA_ENABLE_RT |
                VERA_POINT_LIGHTS | VERA_RESTIR_DI | VERA_RESTIR_FAST;
    cfg.scale_percent = 100;
    cfg.temporal = 4;
    cfg.jitter = 1;
    const auto lights = readPointLights("results/night/bistro.lights");
    if (lights.size() != 427)
        throw std::runtime_error("Wrong rig");
    auto make = [&](unsigned mode) {
        auto variant = cfg;
        variant.flags |= mode;
        vera::Renderer renderer(variant);
        if (renderer.fullRateGI() != VERA_GI_FAST ||
            bool(renderer.backend().enabled & VERA_CAP_SER_NV) != bool(mode))
            throw std::runtime_error("Unexpected GPU mode");
        renderer.setPointLights(lights);
        return renderer;
    };
    std::array renderers{make(0), make(VERA_RAYGEN), make(VERA_SER_SURFACE)};
    std::array<Frame, 3> images;
    auto f = vera_default_frame();
    f.work = VERA_WORLD;
    f.manual_camera = 1;
    f.effects = 15;
    f.budget_ms = 0;
    std::puts("view,frame,pair,pixels,abs_rgb8,squared_rgb8,signed_rgb8,over2,over8,peak,depth_mismatch");
    unsigned tick = 0;
    for (auto &view : views) {
        for (int i = -32; i < view.frames; ++i, ++tick) {
            float offset =
                view.travel * (float(std::max(0, i)) / (view.frames - 1) - .5f) / std::hypot(6.3f, 9.8f);
            std::copy_n(view.eye.data(), 3, f.eye);
            std::copy_n(view.target.data(), 3, f.target);
            f.eye[0] += 6.3f * offset;
            f.target[0] += 6.3f * offset;
            f.eye[2] += 9.8f * offset;
            f.target[2] += 9.8f * offset;
            f.camera_cut = i == -32;
            f.seconds = tick / 120.f;
            f.capture = i >= 0;
            for (unsigned j = 0; j < renderers.size(); ++j) {
                auto &r = renderers[j];
                auto ticket = r.render(f);
                if (!f.capture)
                    continue;
                auto m = r.wait(ticket.value);
                if (m.missing_pages || m.upload_failures || !m.ray_bytes || m.revision != 1)
                    throw std::runtime_error("Incomplete scene");
                for (float rate : m.rates)
                    if (rate != 1)
                        throw std::runtime_error("Unexpected rate");
                if (!vera_read(r.get(), ticket.value, images[j].rgb.data(), images[j].depth.data(), size))
                    throw std::runtime_error(vera_error());
            }
            if (!f.capture)
                continue;
            compare(images[1], images[0], view.name, i, "raygen-compute");
            compare(images[2], images[0], view.name, i, "surface-compute");
            compare(images[2], images[1], view.name, i, "surface-raygen");
        }
        std::fflush(stdout);
        std::fprintf(stderr, "Completed %s\n", view.name);
    }
} catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
