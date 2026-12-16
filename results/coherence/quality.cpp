// Static image diagnostic. All captures are untimed, after native temporal filtering.
// Keep only a batch and an exact 16-bit sum of the later reference frames.
#include <vera/vera.hpp>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {
constexpr int width = 3440, height = 1440, pixels = width * height;
constexpr int warmup = 96, frames = 16, referenceStart = 160, referenceFrames = 64;
constexpr int block = 8;
static_assert(width % block == 0 && height % block == 0);
static_assert(referenceStart >= warmup + frames && referenceFrames * 255 <= 65535);
using Image = std::vector<uint32_t>;
using Batch = std::array<Image, frames>;
using Sum = std::vector<std::array<uint16_t, 3>>;

int channel(uint32_t rgba, int c) { return (rgba >> (8 * c)) & 255; }

void capture(uint32_t overrideFlag, Batch &batch, Sum &reference) {
    const bool original = overrideFlag == VERA_REFERENCE_RT;
    auto cfg = vera_default_config();
    cfg.scene = "build/bistro/exterior.vera";
    cfg.flags = VERA_DAYLIGHT | VERA_COMPACT | VERA_DEFERRED | VERA_RESIDENT | VERA_ENABLE_RT;
    cfg.flags |= overrideFlag;
    cfg.width = width;
    cfg.height = height;
    cfg.scale_percent = 100;
    cfg.temporal = 4;
    cfg.jitter = 1;
    vera::Renderer renderer(cfg);
    auto f = vera_default_frame();
    f.work = VERA_WORLD;
    f.manual_camera = 1;
    f.eye[0] = -12;
    f.eye[1] = 3.7f;
    f.eye[2] = 5;
    f.target[0] = -2.2f;
    f.target[1] = 3.5f;
    f.target[2] = -1.3f;
    f.seconds = 0;
    f.effects = 15;
    f.budget_ms = 0;
    Image scratch(pixels);
    const int end = original ? referenceStart + referenceFrames : warmup + frames;
    for (int i = 0; i < end; ++i) {
        f.camera_cut = i == 0;
        f.capture = (i >= warmup && i < warmup + frames) || i >= referenceStart;
        auto ticket = renderer.render(f);
        if (!f.capture)
            continue;
        auto m = renderer.wait(ticket.value);
        if (m.missing_pages || m.upload_failures || m.revision != 1 || !m.ray_bytes)
            throw std::runtime_error("Invalid resident ray-traced scene");
        for (auto rate : m.rates)
            if (rate != 1.f)
                throw std::runtime_error("Unexpected ray sampling rate");
        Image &img = i >= referenceStart ? scratch : batch[i - warmup];
        img.resize(pixels);
        if (!vera_read(renderer.get(), ticket.value, img.data(), nullptr, pixels))
            throw std::runtime_error(vera_error());
        if (i >= referenceStart)
            for (int j = 0; j < pixels; ++j)
                for (int c = 0; c < 3; ++c)
                    reference[j][c] += channel(img[j], c);
    }
}

void report(const char *label, const Batch &batch, const Sum &reference) {
    double absolute = 0, squared = 0, temporal = 0, spatial = 0;
    for (int i = 0; i < frames; ++i) {
        for (int y = 0; y < height; y += block) {
            for (int x = 0; x < width; x += block) {
                double total[3]{};
                for (int dy = 0; dy < block; ++dy) {
                    for (int dx = 0; dx < block; ++dx) {
                        int j = (y + dy) * width + x + dx;
                        for (int c = 0; c < 3; ++c) {
                            int value = channel(batch[i][j], c);
                            double e = value - double(reference[j][c]) / referenceFrames;
                            absolute += std::abs(e);
                            squared += e * e;
                            total[c] += e;
                            if (i) {
                                int delta = value - channel(batch[i - 1][j], c);
                                temporal += delta * delta;
                            }
                        }
                    }
                }
                for (double v : total)
                    spatial += v * v;
            }
        }
    }
    constexpr double samples = 3.0 * pixels * frames;
    std::printf("%s,%.5f,%.5f,%.5f,%.5f\n", label, absolute / samples, std::sqrt(squared / samples),
                std::sqrt(temporal / (3.0 * pixels * (frames - 1))),
                std::sqrt(spatial / (samples * block * block)));
}
} // namespace

int main() try {
    Batch batch;
    Sum reference(pixels);
    capture(VERA_REFERENCE_RT, batch, reference);
    std::puts(
        "# Untimed Bistro cafe, static 3440x1440, all four RT effects at 100%, native filtered jitter.");
    std::printf("# Test frames %d-%d, mean of original frames %d-%d as a noisy reference. Zero-based.\n",
                warmup, warmup + frames - 1, referenceStart, referenceStart + referenceFrames - 1);
    std::puts(
        "# Display RGB8 units (0-255), all pixels. Temporal RMS uses consecutive frames within each mode.");
    std::puts("mode,mae,rmse,temporal_rms,block8_mean_rmse");
    report("original", batch, reference);
    capture(VERA_INDEPENDENT_AO, batch, reference);
    report("independent", batch, reference);
    capture(0, batch, reference);
    report("shared", batch, reference);
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "Quality test failed: %s\n", e.what());
    return 1;
}
