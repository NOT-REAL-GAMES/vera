// Untimed GPU readback and CPU comparison for tools/night_motion.py.
// Both files store alternating RGBA8 and D32 frames without a header.
#include <vera/vera.hpp>
#include "point_lights.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <vector>

namespace {
constexpr unsigned width = 3440, height = 1440, size = width * height;
struct Frame {
    std::vector<uint32_t> rgb = std::vector<uint32_t>(size);
    std::vector<float> depth = std::vector<float>(size);
    void read(std::istream &s) {
        s.read(reinterpret_cast<char *>(rgb.data()), size * 4);
        s.read(reinterpret_cast<char *>(depth.data()), size * 4);
        if (!s)
            throw std::runtime_error("Incomplete motion capture");
    }
};
struct Camera {
    const char *name;
    std::array<float, 3> eye, target;
    int frames;
};
constexpr Camera views[] = {
    {"canopy", {64, 4.5f, 44}, {73, 7, 38}, 32},
    {"street", {14.6121f, 4.29315f, -41.8093f}, {11.4306f, 3.5987f, -32.3543f}, 32},
    {"corner", {-12, 3.7f, 5}, {-2.2f, 3.5f, -1.3f}, 32},
    {"pan", {-12, 3.7f, 5}, {-2.2f, 3.5f, -1.3f}, 48},
    {"travel", {14.6121f, 4.29315f, -41.8093f}, {11.4306f, 3.5987f, -32.3543f}, 144},
};
void capture(const char *path) {
    std::ofstream out(path, std::ios::binary);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    auto cfg = vera_default_config();
    cfg.width = width;
    cfg.height = height;
    cfg.scene = "build/bistro/exterior.vera";
    cfg.flags = VERA_DAYLIGHT | VERA_RESIDENT | VERA_DEFERRED | VERA_COMPACT | VERA_ENABLE_RT |
                VERA_POINT_LIGHTS | VERA_RESTIR_DI | VERA_RESTIR_FAST;
    cfg.scale_percent = 100;
    cfg.temporal = 4;
    cfg.jitter = 1;
    auto lights = readPointLights("results/night/bistro.lights");
    vera::Renderer renderer(cfg);
    if (lights.size() != 427 || renderer.fullRateGI() != VERA_GI_FAST ||
        (renderer.backend().enabled & VERA_CAP_SER_NV))
        throw std::runtime_error("Unexpected night configuration");
    renderer.setPointLights(lights);
    auto f = vera_default_frame();
    f.work = VERA_WORLD;
    f.manual_camera = 1;
    f.effects = 15;
    f.budget_ms = 0;
    Frame frame;
    unsigned tick = 0;
    for (auto &v : views) {
        for (int i = -32; i < v.frames; ++i, ++tick) {
            std::copy_n(v.eye.data(), 3, f.eye);
            std::copy_n(v.target.data(), 3, f.target);
            if (v.frames == 48) {
                float offset = .9f * (float(std::max(0, i)) / 47 - .5f) / std::hypot(6.3f, 9.8f);
                f.eye[0] += 6.3f * offset;
                f.target[0] += 6.3f * offset;
                f.eye[2] += 9.8f * offset;
                f.target[2] += 9.8f * offset;
            } else if (v.frames == 144) {
                constexpr float dolly[] = {-2.5f, -1.f, 13.f};
                for (int k = 0; k < 3; ++k) {
                    f.eye[k] += ((500 + i) / 999.f) * dolly[k];
                    f.target[k] += ((500 + i) / 999.f) * dolly[k];
                }
            }
            f.camera_cut = i == -32;
            f.seconds = tick / 120.f;
            f.capture = i >= 0 || f.camera_cut;
            auto t = renderer.render(f);
            if (!f.capture)
                continue;
            auto m = renderer.wait(t.value);
            if (m.missing_pages || m.upload_failures || !m.ray_bytes || m.revision != 1)
                throw std::runtime_error("Incomplete scene");
            for (float rate : m.rates)
                if (rate != 1)
                    throw std::runtime_error("Unexpected ray request");
            if (!vera_read(renderer.get(), t.value, frame.rgb.data(), frame.depth.data(), size))
                throw std::runtime_error(vera_error());
            out.write(reinterpret_cast<char *>(frame.rgb.data()), size * 4);
            out.write(reinterpret_cast<char *>(frame.depth.data()), size * 4);
        }
    }
    out.close();
}
void compare(const char *control, const char *candidate) {
    std::ifstream a(control, std::ios::binary), b(candidate, std::ios::binary);
    Frame x, y, prevX, prevY;
    std::puts("view,frame,pixels,absolute,squared,bias,over2,over8,max,depth_mismatch,edge_pixels,base_"
              "temporal,candidate_temporal");
    for (auto &view : views) {
        for (int frame = -1; frame < view.frames; ++frame) {
            x.read(a);
            y.read(b);
            long long absSum = 0, sq = 0, bias = 0, over2 = 0, over8 = 0, depth = 0, edges = 0, base = 0,
                      test = 0;
            int peak = 0;
#pragma omp parallel for reduction(+ : absSum, sq, bias, over2, over8, depth, edges, base, test)             \
    reduction(max : peak) schedule(static)
            for (unsigned i = 0; i < size; ++i) {
                // Reference-only screen-space mask. Include both moving depth
                // boundaries and pixels whose relative view depth changes >1%.
                float z = x.depth[i];
                float limit = .01f * std::max(1e-6f, 1.f - z);
                bool edge = frame > 0 && (std::abs(z - prevX.depth[i]) > limit ||
                                          (i % width && std::abs(z - x.depth[i - 1]) > limit) ||
                                          (i >= width && std::abs(z - x.depth[i - width]) > limit));
                int largest = 0;
                for (int k : {0, 8, 16}) {
                    int l = (x.rgb[i] >> k) & 255;
                    int r = (y.rgb[i] >> k) & 255;
                    int e = r - l;
                    absSum += std::abs(e);
                    sq += e * e;
                    bias += e;
                    largest = std::max(largest, std::abs(e));
                    if (edge) {
                        int t = l - int((prevX.rgb[i] >> k) & 255);
                        int u = r - int((prevY.rgb[i] >> k) & 255);
                        base += t * t;
                        test += u * u;
                    }
                }
                edges += edge;
                over2 += largest > 2;
                over8 += largest > 8;
                peak = std::max(peak, largest);
                depth += z != y.depth[i];
            }
            std::printf("%s,%d,%u,%lld,%lld,%lld,%lld,%lld,%d,%lld,%lld,%lld,%lld\n", view.name, frame, size,
                        absSum, sq, bias, over2, over8, peak, depth, edges, base, test);
            std::swap(x, prevX);
            std::swap(y, prevY);
        }
    }
}
} // namespace
int main(int argc, char **argv) try {
    if (argc == 2)
        capture(argv[1]);
    else if (argc == 3)
        compare(argv[1], argv[2]);
    else
        throw std::runtime_error("Use tools/night_motion.py");
} catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
