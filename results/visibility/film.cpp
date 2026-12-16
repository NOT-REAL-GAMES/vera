// Untimed native cutout. Keep the actual RGB8 values for the comparison.
#include <vera/vera.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {
constexpr int width = 3440, height = 1440, frames = 240;
constexpr int x0 = 362, y0 = 515, w = 480, h = 240, pixels = w * h;
using Image = std::vector<uint32_t>;

Image capture(bool gi) {
    auto config = vera_default_config();
    config.width = width;
    config.height = height;
    config.scene = "build/bistro/exterior.vera";
    config.flags = VERA_ENABLE_RT | VERA_COMPACT | VERA_DEFERRED | VERA_DAYLIGHT | VERA_RESIDENT;
    if (gi)
        config.flags |= VERA_RESTIR_FAST;
    config.temporal = 4;
    config.jitter = 1;
    vera::Renderer renderer(config);
    if (renderer.fullRateGI() != (gi ? VERA_GI_FAST : VERA_GI_SHARED))
        throw std::runtime_error("Unexpected renderer fallback");
    auto f = vera_default_frame();
    f.manual_camera = 1;
    f.work = VERA_WORLD;
    f.effects = 15;
    f.eye[0] = -12;
    f.eye[1] = 3.7f;
    f.eye[2] = 5;
    f.target[0] = -2.2f;
    f.target[1] = 3.5f;
    f.target[2] = -1.3f;
    Image full(width * height), crop((frames + 1) * pixels);
    for (int i = -96; i < frames; ++i) {
        f.capture = i >= -1;
        f.seconds = float(i + 96) / 120.f;
        auto t = renderer.render(f);
        if (!f.capture)
            continue;
        auto m = renderer.wait(t.value);
        if (m.missing_pages || m.upload_failures || m.rates[3] != 1 ||
            !vera_read(renderer.get(), t.value, full.data(), nullptr, full.size()))
            throw std::runtime_error("Could not capture the native full-rate view");
        for (int y = 0; y < h; ++y)
            std::copy_n(full.data() + (y + y0) * width + x0, w, crop.data() + (i + 1) * pixels + y * w);
    }
    return crop;
}
} // namespace

int main() try {
    const Image sequence[] = {capture(false), capture(true)};
    Image output(2 * w * (2 * h + 80), 0xff161412);
    int64_t squares[2]{};
    for (int i = 1; i <= frames; ++i) {
        for (int mode = 0; mode < 2; ++mode)
            for (int j = 0; j < pixels; ++j) {
                auto a = sequence[mode][i * pixels + j];
                auto b = sequence[mode][(i - 1) * pixels + j];
                auto offset = (40 + j / w) * w * 2 + mode * w + j % w;
                output[offset] = a;
                uint32_t delta = 0xff000000;
                for (int k : {0, 8, 16}) {
                    int d = std::abs(int((a >> k) & 255) - int((b >> k) & 255));
                    squares[mode] += d * d;
                    delta |= uint32_t(std::min(255, 8 * d)) << k;
                }
                output[offset + (h + 40) * 2 * w] = delta;
            }
        if (std::fwrite(output.data(), 4, output.size(), stdout) != output.size())
            throw std::runtime_error("Video output failed");
    }
    for (int i = 0; i < 2; ++i)
        std::fprintf(stderr, "%s,%.6f\n", i ? "fast" : "shared",
                     std::sqrt(squares[i] / (3.0 * pixels * frames)));
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
