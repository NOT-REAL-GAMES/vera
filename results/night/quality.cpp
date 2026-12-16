// Untimed, paired Bistro captures. Use quality.sh from the project root.
// Reference means exhaustive direct lighting. All other effects (including
// jitter and reconstruction) remain active and run on matching frame indices.
#include <vera/vera.hpp>
#include "point_lights.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {
using Image = std::vector<uint32_t>;
using Path = std::filesystem::path;
struct Mode {
    const char *name;
    uint32_t flag;
};
constexpr Mode reference{"reference", VERA_DI_REFERENCE}, base{"base", 0}, di{"di", VERA_RESTIR_DI};
constexpr int cutFrames = 8, settled = 32, settledFrames = 16, filmWarmup = 96, filmFrames = 240;

struct Scene {
    Path folder;
    std::vector<VeraPointLight> lights;
    std::string view;
    int width, height;
    VeraFrame camera;
};

template <class Callback> uint64_t capture(const Scene &scene, Mode mode, bool film, Callback read) {
    std::fprintf(stderr, "Capturing %s %s (%zu lights)\n", scene.view.c_str(), mode.name,
                 scene.lights.size());
    auto cfg = vera_default_config();
    cfg.scene = "build/bistro/exterior.vera";
    cfg.flags = VERA_DAYLIGHT | VERA_POINT_LIGHTS | VERA_ENABLE_RT | VERA_COMPACT | VERA_DEFERRED |
                VERA_RESIDENT | mode.flag;
    cfg.width = scene.width;
    cfg.height = scene.height;
    cfg.scale_percent = 100;
    cfg.temporal = 4;
    cfg.jitter = 1;
    vera::Renderer renderer(cfg);
    if (!vera_set_point_lights(renderer.get(), scene.lights.data(), uint32_t(scene.lights.size())))
        throw std::runtime_error(vera_error());
    if (renderer.fullRateGI() != VERA_GI_SHARED)
        throw std::runtime_error("Unexpected GI fallback");

    const int start = film ? -filmWarmup : -4;
    const int end = film ? filmFrames : settled + settledFrames;
    Image image(size_t(scene.width) * scene.height);
    uint64_t bytes = 0;
    for (int i = start; i < end; ++i) {
        auto f = scene.camera;
        f.seconds = float(i - start) / 120.f;
        f.camera_cut = i == start || (!film && i == 0);
        // Seed the quality test with an offset camera before the explicit cut.
        if (!film && i < 0)
            f.eye[0] -= 1.f;
        f.capture = film ? i >= -1 : (i >= 0 && i < cutFrames) || i >= settled;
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

int channel(uint32_t rgba, int shift) { return (rgba >> shift) & 255; }

struct Metrics {
    int frames{};
    int64_t absolute{}, squared{}, bias{}, over8{}, temporal{}, refTemporal{}, deltaError{};

    void add(const Image &image, const Image &ref, const Image &prior, const Image &priorRef) {
        for (size_t j = 0; j < image.size(); ++j) {
            int peak = 0;
            for (int shift : {0, 8, 16}) {
                int value = channel(image[j], shift), expected = channel(ref[j], shift);
                int e = value - expected;
                absolute += std::abs(e);
                squared += e * e;
                bias += e;
                peak = std::max(peak, std::abs(e));
                if (frames) {
                    int a = value - channel(prior[j], shift), b = expected - channel(priorRef[j], shift);
                    temporal += a * a;
                    refTemporal += b * b;
                    deltaError += (a - b) * (a - b);
                }
            }
            over8 += peak > 8;
        }
        ++frames;
    }

    void print(const Scene &scene, Mode mode, bool afterCut) const {
        if (frames != (afterCut ? cutFrames : settledFrames))
            throw std::runtime_error("Incomplete quality window");
        const double pixels = double(scene.width) * scene.height;
        const double samples = 3.0 * pixels * frames, changes = 3.0 * pixels * (frames - 1);
        std::printf("%s,%s,%s,%d,%d,%zu,%d,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f\n", scene.view.c_str(),
                    mode.name, afterCut ? "cut" : "settled", scene.width, scene.height, scene.lights.size(),
                    frames, absolute / samples, std::sqrt(squared / samples), std::sqrt(temporal / changes),
                    std::sqrt(refTemporal / changes), std::sqrt(deltaError / changes), bias / samples,
                    100.0 * over8 / (pixels * frames));
    }
};

void quality(const Scene &scene) {
    // Retain just the 24 reference frames on disk and two adjacent pairs in RAM.
    Path file = scene.folder / "reference.raw";
    uint64_t baseBytes = 0;
    for (Mode mode : {reference, base, di}) {
        bool exact = mode.flag == reference.flag;
        std::fstream stream;
        stream.exceptions(std::ios::failbit | std::ios::badbit);
        stream.open(file, std::ios::binary | (exact ? std::ios::out | std::ios::trunc : std::ios::in));
        Metrics stats;
        Image ref(size_t(scene.width) * scene.height), priorRef(ref.size()), prior(ref.size());
        auto bytes = capture(scene, mode, false, [&](int i, Image &image) {
            auto size = std::streamsize(image.size() * sizeof(uint32_t));
            if (i == 0 || i == settled + settledFrames - 1) {
                auto stem = scene.view + "-" + mode.name + (i == 0 ? "-cut" : "-settled");
                std::ofstream output;
                output.exceptions(std::ios::failbit | std::ios::badbit);
                output.open(scene.folder / (stem + ".rgba"), std::ios::binary);
                output.write(reinterpret_cast<const char *>(image.data()), size);
                output.close();
            }
            if (exact) {
                stream.write(reinterpret_cast<const char *>(image.data()), size);
                return;
            }
            stream.read(reinterpret_cast<char *>(ref.data()), size);
            stats.add(image, ref, prior, priorRef);
            prior.swap(image);
            priorRef.swap(ref);
            if (i == cutFrames - 1 || i == settled + settledFrames - 1) {
                stats.print(scene, mode, i < settled);
                stats = {};
            }
        });
        stream.close();
        if (mode.flag == base.flag)
            baseBytes = bytes;
        if (mode.flag == di.flag && bytes <= baseBytes)
            throw std::runtime_error("Missing DI history allocation");
    }
    std::filesystem::remove(file);
}

void film(const Scene &scene, Mode mode, int w, int h, int x, int y) {
    if (w <= 0 || h <= 0 || x < 0 || y < 0 || x > scene.width - w || y > scene.height - h)
        throw std::runtime_error("Crop is outside the rendered image");
    // Two unscaled panels and 44-pixel caption strips. Keep unclipped RMS
    // measurements separate from the amplified and clipped lower panel.
    const int stride = w * (h + 44);
    Image output(2 * stride, 0xff221815), prior(w * h);
    int64_t squared = 0;
    capture(scene, mode, true, [&](int i, const Image &image) {
        for (int row = 0; row < h; ++row) {
            for (int col = 0; col < w; ++col) {
                int j = row * w + col;
                uint32_t pixel = image[(y + row) * scene.width + x + col];
                uint32_t delta = 0xff000000;
                if (i >= 0) {
                    for (int shift : {0, 8, 16}) {
                        int d = std::abs(channel(pixel, shift) - channel(prior[j], shift));
                        squared += d * d;
                        delta |= uint32_t(std::min(255, 8 * d)) << shift;
                    }
                }
                prior[j] = pixel;
                output[44 * w + j] = pixel;
                output[44 * w + j + stride] = delta;
            }
        }
        if (i >= 0 && std::fwrite(output.data(), sizeof(uint32_t), output.size(), stdout) != output.size())
            throw std::runtime_error("Short video write");
    });
    std::ofstream stats;
    stats.exceptions(std::ios::failbit | std::ios::badbit);
    stats.open(scene.folder / (scene.view + "-film.csv"), std::ios::app);
    stats << mode.name << ',' << w << ',' << h << ',' << x << ',' << y << ',' << filmFrames << ','
          << std::sqrt(squared / (3.0 * w * h * filmFrames)) << '\n';
}
} // namespace

int main(int argc, char **argv) try {
    if (argc != 12 && argc != 17)
        throw std::runtime_error("Use results/night/quality.sh");
    Scene scene{argv[1],
                readPointLights(argv[2]),
                argv[3],
                std::stoi(argv[4]),
                std::stoi(argv[5]),
                vera_default_frame()};
    if (scene.width <= 0 || scene.width > 16384 || scene.height <= 0 || scene.height > 16384 ||
        scene.lights.empty())
        throw std::runtime_error("Invalid resolution or empty light rig");
    auto &f = scene.camera;
    f.work = VERA_WORLD;
    f.effects = VERA_SHADOW | VERA_REFLECTION | VERA_AO | VERA_GI;
    f.manual_camera = 1;
    f.budget_ms = 0;
    for (int i = 0; i < 3; ++i) {
        f.eye[i] = std::stof(argv[6 + i]);
        f.target[i] = std::stof(argv[9 + i]);
    }
    if (argc == 12)
        quality(scene);
    else
        film(scene, std::string(argv[12]) == "di" ? di : base, std::stoi(argv[13]), std::stoi(argv[14]),
             std::stoi(argv[15]), std::stoi(argv[16]));
    if (std::fflush(stdout))
        throw std::runtime_error("Output flush failed");
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "Night quality failed: %s\n", e.what());
    return 1;
}
