// Paired native RGB8 diagnostics. Capture both fast-GI builds independently of timings.
// Keep only the strict images on disk. Stream comparisons and accumulate the shared
// reference in 16-bit channels, with no quantization of its 64-frame mean.
#include <vera/vera.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string_view>
#include <vector>

namespace {
constexpr int width = 3440, height = 1440, pixels = width * height, block = 8;
constexpr int refStart = 160, refCount = 64;
constexpr int cut = 32, settled = 96, canopy = 112, travel = 144;
struct Window {
    const char *name;
    int begin, count;
};
constexpr Window windows[] = {
    {"cut", cut, 8}, {"settled", settled, 16}, {"canopy", canopy + 24, 8}, {"travel", travel + 24, 8}};
constexpr int cafeFrames = windows[0].count + windows[1].count;
static_assert(width % block == 0 && height % block == 0 && 255 * refCount <= 65535);
using Image = std::vector<uint32_t>;
using Sum = std::vector<std::array<uint16_t, 3>>;

int channel(uint32_t color, int c) { return (color >> (8 * c)) & 255; }

struct Stats {
    int frames{};
    int64_t absolute{}, squared{}, temporal{}, spatial{}, bias{}, over8{}, over16{};
    std::array<int64_t, 3> over8rgb{}, over16rgb{};

    // Reference samples use a 1/64 code-value unit for exact arithmetic.
    template <typename Reference> void add(const Image &image, const Image &prior, Reference ref) {
        for (int y = 0; y < height; y += block)
            for (int x = 0; x < width; x += block) {
                int64_t totals[3]{};
                for (int dy = 0; dy < block; ++dy)
                    for (int dx = 0; dx < block; ++dx) {
                        int j = (y + dy) * width + x + dx;
                        int peak = 0;
                        for (int c = 0; c < 3; ++c) {
                            int value = channel(image[j], c);
                            int e = value * refCount - ref(j, c);
                            int a = std::abs(e);
                            peak = std::max(peak, a);
                            absolute += a;
                            squared += e * e;
                            totals[c] += e;
                            over8rgb[c] += a > 8 * refCount;
                            over16rgb[c] += a > 16 * refCount;
                            if (frames) {
                                int delta = value - channel(prior[j], c);
                                temporal += delta * delta;
                            }
                        }
                        over8 += peak > 8 * refCount;
                        over16 += peak > 16 * refCount;
                    }
                for (auto v : totals) {
                    spatial += v * v;
                    bias += v;
                }
            }
        ++frames;
    }

    void print(const char *mode, const char *ref, const Window &w) const {
        if (frames != w.count)
            throw std::runtime_error("Incomplete quality window");
        double samples = 3.0 * pixels * frames, pct = 100.0 / (pixels * frames);
        std::printf("%s,%s,%s,%d,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f", mode, ref, w.name, frames,
                    absolute / samples / refCount, std::sqrt(squared / samples) / refCount,
                    std::sqrt(temporal / (3.0 * pixels * (frames - 1))),
                    std::sqrt(spatial / samples) / (block * refCount), bias / samples / refCount, over8 * pct,
                    over16 * pct);
        for (auto n : over8rgb)
            std::printf(",%.7f", n * pct);
        for (auto n : over16rgb)
            std::printf(",%.7f", n * pct);
        std::puts("");
        std::fflush(stdout);
    }
};

void pose(VeraFrame &f, int i, bool shared) {
    f.camera_cut = i == 0 || i == cut || (!shared && (i == canopy || i == travel));
    f.seconds = float(i) / 120.f;
    if (shared || i < canopy) {
        f.eye[0] = i < cut ? -14.f + float(i) / 120.f : -12.f;
        f.eye[1] = i < cut ? 5.3f : 3.7f;
        f.eye[2] = i < cut ? 6.7f : 5.f;
        f.target[0] = -2.2f;
        f.target[1] = 3.5f;
        f.target[2] = -1.3f;
    } else if (i < travel) {
        f.eye[0] = 64;
        f.eye[1] = 4.5f;
        f.eye[2] = 44;
        f.target[0] = 73;
        f.target[1] = 7;
        f.target[2] = 38;
    } else {
        constexpr float eye[] = {14.6121f, 4.29315f, -41.8093f};
        constexpr float target[] = {11.4306f, 3.5987f, -32.3543f};
        constexpr float dolly[] = {-2.5f, -1.f, 13.f};
        float t = float(i - travel + 476) / 999.f;
        for (int k = 0; k < 3; ++k) {
            f.eye[k] = eye[k] + t * dolly[k];
            f.target[k] = target[k] + t * dolly[k];
        }
    }
}

template <typename Read> void capture(bool shared, Read read) {
    auto cfg = vera_default_config();
    cfg.scene = "build/bistro/exterior.vera";
    cfg.flags = VERA_DAYLIGHT | VERA_COMPACT | VERA_DEFERRED | VERA_RESIDENT | VERA_ENABLE_RT;
    if (!shared)
        cfg.flags |= VERA_RESTIR_FAST;
    cfg.width = width;
    cfg.height = height;
    cfg.scale_percent = 100;
    cfg.temporal = 4;
    cfg.jitter = 1;
    vera::Renderer renderer(cfg);
    if (vera_full_rate_gi(renderer.get()) != (shared ? VERA_GI_SHARED : VERA_GI_FAST))
        throw std::runtime_error("Unexpected GI mode or fallback");
    auto f = vera_default_frame();
    f.work = VERA_WORLD;
    f.manual_camera = 1;
    f.effects = 15;
    f.budget_ms = 0;
    Image image(pixels);
    uint64_t bytes = 0;
    for (int i = 0; i < (shared ? refStart + refCount : travel + 32); ++i) {
        pose(f, i, shared);
        const Window *window = nullptr;
        for (auto &w : windows)
            if (i >= w.begin && i < w.begin + w.count && (!shared || i < canopy))
                window = &w;
        f.capture = window || (shared && i >= refStart);
        auto t = renderer.render(f);
        if (!f.capture)
            continue;
        auto m = renderer.wait(t.value);
        if (m.missing_pages || m.upload_failures || m.revision != 1 || !m.ray_bytes ||
            (bytes && bytes != m.vram_bytes))
            throw std::runtime_error("Invalid resident scene or allocation change");
        bytes = m.vram_bytes;
        for (auto r : m.rates)
            if (r != 1.f)
                throw std::runtime_error("Unexpected ray sampling rate");
        image.resize(pixels);
        if (!vera_read(renderer.get(), t.value, image.data(), nullptr, pixels))
            throw std::runtime_error(vera_error());
        read(window, i, image);
    }
}

Sum sharedReference() {
    Sum sum(pixels);
    std::array<Image, cafeFrames> batch;
    int count = 0;
    capture(true, [&](const Window *w, int, Image &image) {
        if (w)
            batch.at(count++).swap(image);
        else
            for (int j = 0; j < pixels; ++j)
                for (int c = 0; c < 3; ++c)
                    sum[j][c] += channel(image[j], c);
    });
    int k = 0;
    for (auto &w : windows) {
        if (w.begin >= canopy)
            break;
        Stats s;
        for (int i = 0; i < w.count; ++i, ++k)
            s.add(batch[k], batch[i ? k - 1 : k], [&](int j, int c) { return sum[j][c]; });
        s.print("shared", "shared64", w);
    }
    return sum;
}

void compare(bool includeShared) {
    std::puts("# Native 3440x1440 RGB8, filtered jitter, all four effects fixed at 100%. Untimed.");
    std::puts("# Both strict and fast use VERA_RESTIR_FAST. Strict comparisons use the same frame and pose.");
    std::puts("# Cafe frames 32-39 after cut and 96-111 settled. Shared64 averages frames 160-223.");
    std::puts(
        "# Canopy and street each warm up 24 frames after cut. Travel uses dolly poses 500-507 of 0-999.");
    std::puts("# Temporal RMS is within-mode frame difference and includes camera motion. Block RMSE uses "
              "8x8 RGB means.");
    std::puts("# Signed mean is mode minus reference. Tails count pixels above absolute thresholds, any or "
              "individual RGB channel.");
    std::puts("mode,reference,window,frames,mae,rmse,temporal_rms,block8_mean_rmse,signed_mean,any_gt8_pct,"
              "any_gt16_pct,r_gt8_pct,g_gt8_pct,b_gt8_pct,r_gt16_pct,g_gt16_pct,b_gt16_pct");
    const Sum sum = includeShared ? sharedReference() : Sum{};
    Image strict(pixels), prevStrict(pixels), prevFast(pixels);
    Stats direct, strictNoise, fastNoise;
    capture(false, [&](const Window *w, int i, Image &fast) {
        if (std::fread(strict.data(), sizeof(uint32_t), pixels, stdin) != pixels)
            throw std::runtime_error("Short strict capture");
        direct.add(fast, prevFast, [&](int j, int c) { return channel(strict[j], c) * refCount; });
        bool cafe = includeShared && i < canopy;
        if (cafe) {
            auto mean = [&](int j, int c) { return sum[j][c]; };
            strictNoise.add(strict, prevStrict, mean);
            fastNoise.add(fast, prevFast, mean);
        }
        if (i + 1 == w->begin + w->count) {
            direct.print("fast", "strict", *w);
            if (cafe) {
                strictNoise.print("strict", "shared64", *w);
                fastNoise.print("fast", "shared64", *w);
            }
            direct = strictNoise = fastNoise = Stats{};
        }
        prevStrict.swap(strict);
        prevFast.swap(fast);
    });
    if (std::fgetc(stdin) != EOF || std::ferror(stdin))
        throw std::runtime_error("Unexpected strict capture size or read failure");
}
} // namespace

int main(int argc, char **argv) try {
    if (argc == 2 && std::string_view(argv[1]) == "strict") {
        capture(false, [](const Window *, int, const Image &image) {
            if (std::fwrite(image.data(), sizeof(uint32_t), pixels, stdout) != pixels)
                throw std::runtime_error("Cannot write strict capture");
        });
        if (std::fflush(stdout))
            throw std::runtime_error("Cannot flush strict capture");
    } else if (argc >= 2 && std::string_view(argv[1]) == "compare") {
        compare(argc == 2);
    } else
        return 2;
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "Visibility quality failed: %s\n", e.what());
    return 1;
}
