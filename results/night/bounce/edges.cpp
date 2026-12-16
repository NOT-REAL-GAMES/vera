// Untimed fixed-rate captures. Run edges.sh to use a fresh process per library.
// The same DI reference frames, including sampled bounce noise, define all masks.
#include <vera/vera.hpp>
#include "point_lights.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace {
constexpr int width = 3440, height = 1440, cropX = 1160, cropY = 778, w = 1536, h = 544;
constexpr int warmup = 32, frames = 48;
constexpr float travel = .9f, step = travel / (frames - 1);
using Image = std::vector<uint32_t>;
using Depth = std::vector<float>;

int rgb(uint32_t c, int shift) { return (c >> shift) & 255; }
int luma(uint32_t c) { return (54 * rgb(c, 0) + 183 * rgb(c, 8) + 19 * rgb(c, 16)) >> 8; }

// Mirror src/reconstruct.cpp's subpixel phase and world.cpp's perspective.
float jitter(int frame, int base) {
    float result = -.5f, scale = 1;
    for (int i = frame % 32 + 1; i; i /= base) {
        scale /= base;
        result += scale * (i % base);
    }
    return result;
}
float distanceZ(float z) { return .06f / (1 - z * (1 - .06f / 1000)); }

void mark(Image &ref, const Image &full, const Depth &z, const Depth &prev, int frame) {
    // The lateral dolly follows camera +X, preserving clip W. A much nearer
    // previous sample suggests a reveal. This nearest-depth mask can include
    // changes of subpixel coverage on thin silhouettes.
    const float scale = step * (.5f * height) / std::tan(34.f * .01745329252f);
    const float dx = jitter(frame - 1, 2) - jitter(frame, 2);
    const float dy = jitter(frame - 1, 3) - jitter(frame, 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            int k = (cropY + y) * width + cropX + x;
            int center = luma(full[k]);
            unsigned flags = 1;
            for (int d : {-1, 1, -width, width})
                if (std::abs(center - luma(full[k + d])) >= 12)
                    flags |= 2;
            if (frame > warmup && z[k] < 1) {
                float depth = distanceZ(z[k]);
                int px = int(cropX + x + .5f + dx + scale / depth);
                int py = int(cropY + y + .5f + dy);
                if (px >= 0 && px < width && py >= 0 && py < height &&
                    distanceZ(prev[py * width + px]) < .95f * depth)
                    flags |= 4;
            }
            ref[y * w + x] = (full[k] & 0xffffffu) | (flags << 24);
        }
}

struct Stats {
    int64_t pixels{}, pairs{}, absolute{}, squared{}, signedSum{}, over8{}, residual{}, temporal{},
        refChange{};
    void add(uint32_t value, uint32_t ref, uint32_t before, uint32_t priorRef, bool paired) {
        ++pixels;
        pairs += paired;
        int peak = 0;
        for (int shift : {0, 8, 16}) {
            int e = rgb(value, shift) - rgb(ref, shift);
            absolute += std::abs(e);
            signedSum += e;
            squared += e * e;
            peak = std::max(peak, std::abs(e));
            if (paired) {
                int a = rgb(value, shift) - rgb(before, shift);
                int b = rgb(ref, shift) - rgb(priorRef, shift);
                temporal += a * a;
                refChange += b * b;
                residual += (a - b) * (a - b);
            }
        }
        over8 += peak > 8;
    }
    void report(const char *mode, const char *mask, size_t lights) const {
        if (!pairs)
            throw std::runtime_error("Empty edge or reveal mask");
        double n = 3.0 * pixels, d = 3.0 * pairs;
        std::printf("%s,%s,%zu,%d,%d,%d,%d,%d,%d,%lld,%lld,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f\n", mode, mask,
                    lights, warmup, frames, cropX, cropY, w, h, (long long)pixels, (long long)pairs,
                    absolute / n, std::sqrt(squared / n), signedSum / n, 100.0 * over8 / pixels,
                    std::sqrt(temporal / d), std::sqrt(refChange / d), std::sqrt(residual / d));
    }
};
} // namespace

int main(int argc, char **argv) try {
    if (argc != 4)
        throw std::runtime_error("Use results/night/bounce/edges.sh");
    bool exact = std::string(argv[1]) == "reference";
    auto lights = readPointLights(argv[2]);
    auto cfg = vera_default_config();
    cfg.scene = "build/bistro/exterior.vera";
    cfg.flags = VERA_DAYLIGHT | VERA_POINT_LIGHTS | VERA_ENABLE_RT | VERA_COMPACT | VERA_DEFERRED |
                VERA_RESIDENT | (exact ? VERA_DI_REFERENCE : VERA_RESTIR_DI);
    cfg.width = width;
    cfg.height = height;
    cfg.scale_percent = 100;
    cfg.temporal = 4;
    cfg.jitter = 1;
    vera::Renderer renderer(cfg);
    renderer.setPointLights(lights);
    if (renderer.fullRateGI() != VERA_GI_SHARED)
        throw std::runtime_error("Expected shared diffuse GI");
    auto f = vera_default_frame();
    f.work = VERA_WORLD;
    f.manual_camera = 1;
    f.effects = 15;
    f.budget_ms = 0;
    f.eye[1] = 3.7f;
    f.target[1] = 3.5f;

    std::fstream raw;
    raw.exceptions(std::ios::badbit | std::ios::failbit);
    raw.open(argv[3], std::ios::binary | (exact ? std::ios::out | std::ios::trunc : std::ios::in));
    std::array<Stats, 3> stats{};
    Image full(width * height), ref(w * h), priorRef(w * h), prior(w * h);
    Depth z(exact ? width * height : 0), prev(z.size());
    uint64_t bytes = 0;
    for (int i = -warmup; i < frames; ++i) {
        float t = (std::max(0, i) * step - travel * .5f) / std::hypot(6.3f, 9.8f);
        f.eye[0] = -12 + t * 6.3f;
        f.eye[2] = 5 + t * 9.8f;
        f.target[0] = -2.2f + t * 6.3f;
        f.target[2] = -1.3f + t * 9.8f;
        f.camera_cut = i == -warmup;
        f.seconds = float(i + warmup) / 120;
        f.capture = i >= 0;
        auto ticket = renderer.render(f);
        if (!f.capture)
            continue;
        auto m = renderer.wait(ticket.value);
        if (m.missing_pages || m.upload_failures || m.revision != 1 || !m.ray_bytes || !m.vram_bytes ||
            (bytes && m.vram_bytes != bytes))
            throw std::runtime_error("Incomplete resident RT capture");
        bytes = m.vram_bytes;
        for (auto rate : m.rates)
            if (rate != 1.f)
                throw std::runtime_error("Partial sampling in edge test");
        if (!vera_read(renderer.get(), ticket.value, full.data(), exact ? z.data() : nullptr, full.size()))
            throw std::runtime_error(vera_error());
        auto size = std::streamsize(ref.size() * sizeof(uint32_t));
        if (exact) {
            mark(ref, full, z, prev, i + warmup);
            raw.write(reinterpret_cast<const char *>(ref.data()), size);
            prev.swap(z);
            continue;
        }
        raw.read(reinterpret_cast<char *>(ref.data()), size);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                int j = y * w + x;
                auto pixel = full[(y + cropY) * width + x + cropX];
                for (unsigned k = 0; k < stats.size(); ++k)
                    if (ref[j] & (1u << (24 + k)))
                        stats[k].add(pixel, ref[j], prior[j], priorRef[j], i > 0);
                prior[j] = pixel;
            }
        priorRef.swap(ref);
    }
    if (exact) {
        raw.write(reinterpret_cast<const char *>(&bytes), sizeof(bytes));
    } else {
        uint64_t refBytes = 0;
        raw.read(reinterpret_cast<char *>(&refBytes), sizeof(refBytes));
        if (bytes != refBytes + 2ull * 16 * width * height)
            throw std::runtime_error("Missing expected DI history allocation");
    }
    raw.close();
    if (!exact) {
        stats[0].report(argv[1], "crop", lights.size());
        stats[1].report(argv[1], "edges", lights.size());
        stats[2].report(argv[1], "reveals", lights.size());
    }
    std::fprintf(stderr, "%s captured %d frames, %zu lights, %llu VRAM bytes\n", argv[1], frames,
                 lights.size(), (unsigned long long)bytes);
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "Edge replay failed: %s\n", e.what());
    return 1;
}
