// Untimed Bistro quality regression. Compare both settled and post-cut images
// with static means from the original and shared-ray paths.
#include <vera/vera.hpp>
#include <array>
#include <cmath>
#include <cstdio>
#include <span>
#include <vector>

namespace {
constexpr int width = 3440, height = 1440, pixels = width * height;
constexpr int cut = 32, cutFrames = 8, settled = 96, settledFrames = 16;
constexpr int referenceStart = 160, referenceFrames = 64, block = 8;
static_assert(width % block == 0 && height % block == 0);
static_assert(cut + cutFrames <= settled && settled + settledFrames <= referenceStart);
static_assert(referenceFrames * 255 <= 65535);
using Image = std::vector<uint32_t>;
using Batch = std::array<Image, cutFrames + settledFrames>;
using Sum = std::vector<std::array<uint16_t, 3>>;

int channel(uint32_t rgba, int c) { return (rgba >> (8 * c)) & 255; }

uint64_t capture(uint32_t variant, VeraFullRateGI expected, Batch &batch, Sum *reference) {
    auto cfg = vera_default_config();
    cfg.scene = "build/bistro/exterior.vera";
    cfg.flags = VERA_DAYLIGHT | VERA_COMPACT | VERA_DEFERRED | VERA_RESIDENT | VERA_ENABLE_RT | variant;
    cfg.width = width;
    cfg.height = height;
    cfg.scale_percent = 100;
    cfg.temporal = 4;
    cfg.jitter = 1;
    vera::Renderer renderer(cfg);
    if (vera_full_rate_gi(renderer.get()) != expected)
        throw std::runtime_error("Unexpected GI mode or fallback");
    auto f = vera_default_frame();
    f.work = VERA_WORLD;
    f.manual_camera = 1;
    f.target[0] = -2.2f;
    f.target[1] = 3.5f;
    f.target[2] = -1.3f;
    f.effects = VERA_SHADOW | VERA_REFLECTION | VERA_AO | VERA_GI;
    f.budget_ms = 0;
    Image scratch;
    uint64_t bytes = 0;
    const int end = reference ? referenceStart + referenceFrames : settled + settledFrames;
    for (int i = 0; i < end; ++i) {
        // Keep the jump below the 25 m automatic cut threshold. Only the explicit
        // cut tells history consumers to discard the preceding camera motion.
        f.seconds = float(i) / 120.f;
        f.eye[0] = i < cut ? -14.f + float(i) / 120.f : -12.f;
        f.eye[1] = i < cut ? 5.3f : 3.7f;
        f.eye[2] = i < cut ? 6.7f : 5.f;
        f.camera_cut = i == 0 || i == cut;
        bool afterCut = i >= cut && i < cut + cutFrames;
        f.capture = afterCut || (i >= settled && i < settled + settledFrames) || i >= referenceStart;
        auto ticket = renderer.render(f);
        if (!f.capture)
            continue;
        auto m = renderer.wait(ticket.value);
        if (m.missing_pages || m.upload_failures || m.revision != 1 || !m.ray_bytes)
            throw std::runtime_error("Invalid resident ray-traced scene");
        for (auto rate : m.rates)
            if (rate != 1.f)
                throw std::runtime_error("Unexpected ray sampling rate");
        if (bytes && bytes != m.vram_bytes)
            throw std::runtime_error("Unexpected residency change");
        bytes = m.vram_bytes;
        Image &img = i >= referenceStart ? scratch : batch[afterCut ? i - cut : cutFrames + i - settled];
        img.resize(pixels);
        if (!vera_read(renderer.get(), ticket.value, img.data(), nullptr, pixels))
            throw std::runtime_error(vera_error());
        if (i >= referenceStart)
            for (int j = 0; j < pixels; ++j)
                for (int c = 0; c < 3; ++c)
                    (*reference)[j][c] += channel(img[j], c);
    }
    return bytes;
}

void report(const char *mode, const char *ref, const char *window, std::span<const Image> batch,
            const Sum &reference) {
    // Express errors in 1/64 of a display code value until the final reduction.
    int64_t signedSum = 0, absolute = 0, squared = 0, temporal = 0, spatial = 0;
    for (size_t i = 0; i < batch.size(); ++i) {
        for (int y = 0; y < height; y += block) {
            for (int x = 0; x < width; x += block) {
                int64_t total[3]{};
                for (int dy = 0; dy < block; ++dy) {
                    for (int dx = 0; dx < block; ++dx) {
                        int j = (y + dy) * width + x + dx;
                        for (int c = 0; c < 3; ++c) {
                            int value = channel(batch[i][j], c);
                            int e = value * referenceFrames - reference[j][c];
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
                for (auto v : total) {
                    signedSum += v;
                    spatial += v * v;
                }
            }
        }
    }
    double samples = 3.0 * pixels * batch.size();
    std::printf("%s,%s,%s,%.5f,%.5f,%.5f,%.5f,%.5f\n", mode, ref, window,
                absolute / samples / referenceFrames, std::sqrt(squared / samples) / referenceFrames,
                std::sqrt(temporal / (3.0 * pixels * (batch.size() - 1))),
                std::sqrt(spatial / samples) / (block * referenceFrames),
                signedSum / samples / referenceFrames);
}
} // namespace

int main() try {
    Batch batch;
    Sum originalMean(pixels), sharedMean(pixels);
    std::puts("# Untimed Bistro cafe, native 3440x1440, four effects at 100%, filtered jitter.");
    std::puts("# Frames 32-39 after a cut from motion and settled frames 96-111, zero-based.");
    std::puts("# References average frames 160-223 of the original fragment path or the shared-ray default.");
    std::puts("# All errors use display RGB8 over all pixels. Both references contain residual noise.");
    std::puts("# Temporal RMS uses consecutive frames within one window. Block RMSE uses aligned 8x8 means.");
    std::puts("# Signed mean is the average channel difference from the reference, positive for brighter.");
    std::puts("mode,reference,window,mae,rmse,temporal_rms,block8_mean_rmse,signed_mean");
    auto compare = [&](const char *mode, const char *ref, const Sum &mean) {
        report(mode, ref, "cut", std::span(batch).first(cutFrames), mean);
        report(mode, ref, "settled", std::span(batch).last(settledFrames), mean);
        std::fflush(stdout);
    };
    const auto original = capture(VERA_REFERENCE_RT, VERA_GI_FRAGMENT, batch, &originalMean);
    compare("original", "original", originalMean);
    const auto shared = capture(0, VERA_GI_SHARED, batch, &sharedMean);
    if (original - shared != 2832120ull * 32)
        throw std::runtime_error("Expected compact full-rate path for the resident Bistro pack");
    compare("shared", "original", originalMean);
    compare("shared", "shared", sharedMean);
    if (capture(VERA_INDEPENDENT_AO, VERA_GI_INDEPENDENT, batch, nullptr) != shared)
        throw std::runtime_error("Expected compact independent AO path");
    compare("independent", "original", originalMean);
    compare("independent", "shared", sharedMean);
    if (capture(VERA_RESTIR_GI, VERA_GI_RESTIR, batch, nullptr) != shared + pixels * 2ull * 32)
        throw std::runtime_error("Expected two 32-byte GI reservoir records per pixel");
    compare("restir", "original", originalMean);
    compare("restir", "shared", sharedMean);
    constexpr uint64_t fastHistory = ((width + 1) / 2) * ((height + 1) / 2) * 2ull * 32;
    if (capture(VERA_RESTIR_FAST, VERA_GI_FAST, batch, nullptr) != shared + fastHistory)
        throw std::runtime_error("Expected two 32-byte GI reservoir records per 2x2 block");
    compare("fast", "original", originalMean);
    compare("fast", "shared", sharedMean);
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "Quality test failed: %s\n", e.what());
    return 1;
}
