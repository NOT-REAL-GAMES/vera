// Untimed night comparison. Both paths use ReSTIR DI. A disjoint 64-frame
// DI-only mean measures consistency with the existing rendering path.
#include <vera/vera.hpp>
#include "point_lights.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {
constexpr int width = 3440, height = 1440, pixels = width * height;
constexpr int cutFrames = 8, settled = 32, settledFrames = 16, meanStart = 80, meanFrames = 64;
constexpr int filmWarmup = 96, filmFrames = 240;
static_assert(meanStart > settled + settledFrames && meanFrames * 255 <= 65535);
using Image = std::vector<uint32_t>;
using Sum = std::vector<std::array<uint16_t, 3>>;
using Path = std::filesystem::path;

struct Scene {
    Path folder;
    std::vector<VeraPointLight> lights;
    std::string view;
    VeraFrame camera;
};

VeraFrame pose(const std::string &view) {
    auto f = vera_default_frame();
    f.work = VERA_WORLD;
    f.effects = VERA_SHADOW | VERA_REFLECTION | VERA_AO | VERA_GI;
    f.manual_camera = 1;
    f.budget_ms = 0;
    std::array<float, 6> camera;
    if (view == "corner")
        camera = {-12, 3.7f, 5, -2.2f, 3.5f, -1.3f};
    else if (view == "street" || view == "travel")
        camera = {14.6121f, 4.29315f, -41.8093f, 11.4306f, 3.5987f, -32.3543f};
    else if (view == "canopy")
        camera = {64, 4.5f, 44, 73, 7, 38};
    else
        throw std::runtime_error("Unknown static Bistro view");
    std::copy_n(camera.data(), 3, f.eye);
    std::copy_n(camera.data() + 3, 3, f.target);
    return f;
}

template <class Callback> uint64_t capture(const Scene &scene, bool fast, bool film, Callback read) {
    std::fprintf(stderr, "Capturing %s %s (%zu lights)\n", scene.view.c_str(), fast ? "DI + Fast GI" : "DI",
                 scene.lights.size());
    auto cfg = vera_default_config();
    cfg.scene = "build/bistro/exterior.vera";
    cfg.flags = VERA_DAYLIGHT | VERA_POINT_LIGHTS | VERA_ENABLE_RT | VERA_COMPACT | VERA_DEFERRED |
                VERA_RESIDENT | VERA_RESTIR_DI;
    if (fast)
        cfg.flags |= VERA_RESTIR_FAST;
    cfg.width = width;
    cfg.height = height;
    cfg.scale_percent = 100;
    cfg.temporal = 4;
    cfg.jitter = 1;
    vera::Renderer renderer(cfg);
    if (!vera_set_point_lights(renderer.get(), scene.lights.data(), uint32_t(scene.lights.size())))
        throw std::runtime_error(vera_error());
    if (renderer.fullRateGI() != (fast ? VERA_GI_FAST : VERA_GI_SHARED))
        throw std::runtime_error("Unexpected GI fallback");

    int start = film ? -filmWarmup : -4;
    int end = film ? filmFrames : (fast ? settled + settledFrames : meanStart + meanFrames);
    Image image(pixels);
    uint64_t bytes = 0;
    for (int i = start; i < end; ++i) {
        auto f = scene.camera;
        f.seconds = float(i - start) / 120.f;
        if (scene.view == "travel") {
            // First 240 steps of the 1,000-frame dolly from bench.sh.
            constexpr float dolly[] = {-2.5f, -1.f, 13.f};
            const float t = float(std::max(i, 0)) / 999.f;
            f.seconds = float(std::max(i, 0) / 120.);
            for (int axis = 0; axis < 3; ++axis) {
                f.eye[axis] += t * dolly[axis];
                f.target[axis] += t * dolly[axis];
            }
        }
        f.camera_cut = i == start || (!film && i == 0);
        if (!film && i < 0)
            f.eye[0] -= 1.f;
        f.capture = film ? i >= 0
                         : (i >= 0 && i < cutFrames) || (i >= settled && i < settled + settledFrames) ||
                               i >= meanStart;
        auto ticket = renderer.render(f);
        if (!f.capture)
            continue;
        auto m = renderer.wait(ticket.value);
        if (m.missing_pages || m.upload_failures || m.revision != 1 || !m.ray_bytes || !m.vram_bytes ||
            (bytes && bytes != m.vram_bytes))
            throw std::runtime_error("Unexpected residency or scene change");
        bytes = m.vram_bytes;
        for (float rate : m.rates)
            if (rate != 1.f)
                throw std::runtime_error("Expected all four effects at 100%");
        if (!vera_read(renderer.get(), ticket.value, image.data(), nullptr, image.size()))
            throw std::runtime_error(vera_error());
        read(i, image);
    }
    return bytes;
}

int channel(uint32_t rgba, int c) { return (rgba >> (8 * c)) & 255; }

struct Metrics {
    int frames{};
    int64_t absolute{}, squared{}, bias{}, over2{}, over4{}, over8{};
    int64_t diDelta{}, fastDelta{}, diMeanSq{}, fastMeanSq{};
    Image priorDI, priorFast;

    void add(const Image &di, const Image &fast, const Sum &mean) {
        for (size_t j = 0; j < di.size(); ++j) {
            int peak = 0;
            for (int c = 0; c < 3; ++c) {
                int a = channel(di[j], c), b = channel(fast[j], c), e = b - a;
                absolute += std::abs(e);
                squared += e * e;
                bias += e;
                peak = std::max(peak, std::abs(e));
                if (frames) {
                    int da = a - channel(priorDI[j], c), db = b - channel(priorFast[j], c);
                    diDelta += da * da;
                    fastDelta += db * db;
                }
                if (!mean.empty()) {
                    int da = a * meanFrames - mean[j][c], db = b * meanFrames - mean[j][c];
                    diMeanSq += da * da;
                    fastMeanSq += db * db;
                }
            }
            over2 += peak > 2;
            over4 += peak > 4;
            over8 += peak > 8;
        }
        priorDI = di;
        priorFast = fast;
        ++frames;
    }

    void report(std::ostream &out, const Scene &scene, const char *window, int expected, int w, int h,
                int x = 0, int y = 0) const {
        if (frames != expected)
            throw std::runtime_error("Incomplete quality window");
        double samples = 3.0 * w * h * frames, changes = 3.0 * w * h * (frames - 1);
        out.precision(9);
        out << scene.view << ',' << window << ',' << w << ',' << h << ',' << x << ',' << y << ','
            << scene.lights.size() << ',' << frames << ',' << absolute / samples << ','
            << std::sqrt(squared / samples) << ',' << bias / samples << ',' << 300.0 * over2 / samples << ','
            << 300.0 * over4 / samples << ',' << 300.0 * over8 / samples << ','
            << std::sqrt(diDelta / changes) << ',' << std::sqrt(fastDelta / changes);
        if (expected != filmFrames)
            out << ',' << std::sqrt(diMeanSq / samples) / meanFrames << ','
                << std::sqrt(fastMeanSq / samples) / meanFrames;
        out << '\n';
    }
};

void save(const Path &path, const Image &image) {
    std::ofstream stream;
    stream.exceptions(std::ios::failbit | std::ios::badbit);
    stream.open(path, std::ios::binary);
    stream.write(reinterpret_cast<const char *>(image.data()), image.size() * sizeof(uint32_t));
    stream.close();
}

void compare(const Scene &scene, bool film, int w, int h, int x, int y) {
    if (scene.view == "travel" && !film)
        throw std::runtime_error("Use --film for the moving camera");
    if (w <= 0 || h <= 0 || x < 0 || y < 0 || x > width - w || y > height - h)
        throw std::runtime_error("Crop outside rendered frame");
    std::ofstream report;
    report.exceptions(std::ios::failbit | std::ios::badbit);
    report.open(scene.folder / (film ? scene.view + "-film.csv" : "quality.csv"), std::ios::app);
    Sum mean(film ? 0 : pixels);
    Metrics metrics;
    Image crop(w * h), di(w * h), panels(film ? 3 * w * h : 0);
    uint64_t diBytes = 0;
    // Stage only paired DI frames. Film stores just the selected native crop.
    auto staging = scene.folder / "di.raw";
    for (bool fast : {false, true}) {
        std::fstream stream;
        stream.exceptions(std::ios::failbit | std::ios::badbit);
        stream.open(staging, std::ios::binary | (fast ? std::ios::in : std::ios::out | std::ios::trunc));
        auto bytes = capture(scene, fast, film, [&](int i, const Image &image) {
            if (!film && i >= meanStart) {
                for (int j = 0; j < pixels; ++j)
                    for (int c = 0; c < 3; ++c)
                        mean[j][c] += channel(image[j], c);
                return;
            }
            if (film)
                for (int row = 0; row < h; ++row)
                    std::copy_n(image.data() + (y + row) * width + x, w, crop.data() + row * w);
            else if (i == 0 || i == settled + settledFrames - 1)
                save(scene.folder /
                         (scene.view + (fast ? "-fast" : "-di") + (i == 0 ? "-cut.rgba" : "-settled.rgba")),
                     image);
            const Image &current = film ? crop : image;
            auto size = std::streamsize(current.size() * sizeof(uint32_t));
            if (!fast) {
                stream.write(reinterpret_cast<const char *>(current.data()), size);
                return;
            }
            stream.read(reinterpret_cast<char *>(di.data()), size);
            metrics.add(di, current, mean);
            if (film) {
                for (int row = 0; row < h; ++row) {
                    for (int col = 0; col < w; ++col) {
                        int j = row * w + col, dst = row * w * 3 + col;
                        panels[dst] = di[j];
                        panels[dst + w] = current[j];
                        uint32_t delta = 0xff000000;
                        for (int c = 0; c < 3; ++c) {
                            int d = std::abs(channel(di[j], c) - channel(current[j], c));
                            delta |= uint32_t(std::min(255, 64 * d)) << (8 * c);
                        }
                        panels[dst + 2 * w] = delta;
                    }
                }
                if (std::fwrite(panels.data(), sizeof(uint32_t), panels.size(), stdout) != panels.size())
                    throw std::runtime_error("Short video write");
            } else if (i == cutFrames - 1) {
                metrics.report(report, scene, "cut", cutFrames, width, height);
                metrics = {};
            }
        });
        stream.close();
        if (!fast)
            diBytes = bytes;
        else if (bytes != diBytes + 2ull * 32 * (width / 2) * (height / 2))
            throw std::runtime_error("Unexpected Fast GI history allocation");
    }
    std::filesystem::remove(staging);
    metrics.report(report, scene, film ? "film" : "settled", film ? filmFrames : settledFrames, w, h, x, y);
    report.close();
}
} // namespace

int main(int argc, char **argv) try {
    if (argc != 4 && argc != 8)
        throw std::runtime_error("Use results/night/gi/quality.sh");
    Scene scene{argv[1], readPointLights(argv[2]), argv[3], pose(argv[3])};
    if (argc == 4)
        compare(scene, false, width, height, 0, 0);
    else
        compare(scene, true, std::stoi(argv[4]), std::stoi(argv[5]), std::stoi(argv[6]), std::stoi(argv[7]));
    if (std::fflush(stdout))
        throw std::runtime_error("Video output flush failed");
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "Night GI comparison failed: %s\n", e.what());
    return 1;
}
