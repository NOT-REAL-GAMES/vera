// Fixed off-origin camera. Check the lit preview before commit, including
// mesh-to-terrain shadows, removal, identical primary depth and open-alone.
#include <vera/vera.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {
constexpr unsigned w = 240, h = 136;
constexpr unsigned center = (h / 2) * w + w / 2;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
struct Capture {
    std::vector<uint32_t> rgb = std::vector<uint32_t>(w * h);
    std::vector<float> z = std::vector<float>(w * h);
    double mean(int x, int y, int channel) const {
        double total = 0;
        for (int j = y - 2; j <= y + 2; ++j)
            for (int i = x - 2; i <= x + 2; ++i)
                total += (rgb[j*w+i] >> (8*channel)) & 255;
        return total / 25;
    }
    void save(const std::string& path) const {
        std::ofstream out(path + ".ppm", std::ios::binary);
        out << "P6\n" << w << " " << h << "\n255\n";
        for (auto p : rgb)
            out.put(char(p)).put(char(p >> 8)).put(char(p >> 16));
    }
};

void run(const char* asset, const char* stage, const std::string& mode, unsigned gpu, const char* prefix) {
    const bool terrain = mode.starts_with("voxel");
    const bool sparse = mode.contains("sparse");
    const bool rays = !mode.ends_with("raster");
    auto cfg = vera_default_config();
    cfg.width = w;
    cfg.height = h;
    cfg.gpu = gpu;
    cfg.scene = terrain ? "voxels:1337" : stage;
    cfg.flags = VERA_DEFERRED | VERA_RESIDENT | VERA_DAYLIGHT | VERA_LIVE_ASSETS;
    if (rays) cfg.flags |= VERA_ENABLE_RT;
    if (terrain && rays) cfg.flags |= VERA_POINT_LIGHTS;
    if (sparse) {
        cfg.flags |= VERA_SPARSE_RT;
        if (mode.ends_with("5x4")) cfg.flags |= VERA_SPARSE_5X4;
        if (mode.ends_with("2x2")) cfg.flags |= VERA_SPARSE_2X2;
        cfg.temporal = 4;
    }
    if (std::getenv("VERA_TEST_VALIDATE")) cfg.flags |= VERA_VALIDATE;
    cfg.vram_bytes = 768ull << 20;
    vera::Renderer renderer(cfg);
    if (terrain) {
        VeraVoxelGenerator flat{};
        flat.eval_column = [](void*, float, float, VeraVoxelColumn* c) {
            *c = {0, -1000, 0, 0, 0, 0, 0, 20};
        };
        flat.default_water_level = -1000;
        renderer.setVoxelGenerator(&flat);
        auto palette = renderer.voxelPalette();
        palette[0] = {{.6f, .6f, .6f}, .8f, {}, 0, 0};
        renderer.setVoxelPalette(palette);
    }
    const VeraPointLight red[] = {{{20, 3, -21}, 15, {160, 1, 1}}};
    auto capture = [&](const char* label, int frames = 1) {
        auto f = vera_default_frame();
        f.work = VERA_WORLD;
        f.effects = rays ? 15 : 0;
        f.manual_camera = 1;
        f.eye[0] = f.target[0] = 17;
        f.eye[1] = 5; f.eye[2] = -16;
        f.target[1] = 1; f.target[2] = -23;
        for (int i = 0; i < 4; ++i) f.minimum[i] = f.maximum[i] = 1;
        Capture result;
        for (int i = 0; i < frames; ++i) {
            f.camera_cut = i == 0;
            f.capture = i + 1 == frames;
            auto t = renderer.render(f);
            if (f.capture) {
                renderer.wait(t.value);
                check(vera_read(renderer.get(), t.value, result.rgb.data(), result.z.data(), w*h), vera_error());
            }
        }
        check(std::all_of(result.z.begin(), result.z.end(), [](float d) {
            return std::isfinite(d) && d >= 0 && d <= 1;
        }), "bad depth");
        if (prefix && label) result.save(std::string(prefix) + "-" + mode + "-" + label);
        return result;
    };
    std::array<float, 16> pose{1, 0, 0, 17, 0, 1, 0, 1, 0, 0, 1, -23, 0, 0, 0, 1};
    auto preview = [&](bool alone) {
        renderer.submitAsset(1, 1, asset, pose.data(), alone);
        const auto deadline = Clock::now() + 30s;
        for (;;) {
            auto status = renderer.assetStatus(1);
            check(!status.failed, status.error);
            if (!status.pending) break;
            check(Clock::now() < deadline, "preview timed out");
            std::this_thread::sleep_for(1ms);
        }
    };
    const int settle = sparse ? 8 : 2;
    const auto floor = capture("floor", settle);
    check(floor.z[center] < 1.f, "missing base floor");
    preview(false);
    const auto mixed = capture("preview", settle);
    check(mixed.z[center] < floor.z[center] - .0005f, "live mesh missing in front of floor");
    check(mixed.mean(w/2,h/2,2) > mixed.mean(w/2,h/2,0) + 10, "texture or cutout lost in preview");
    constexpr unsigned edge = (h-15)*w + 20;
    check(std::abs(mixed.z[edge] - floor.z[edge]) < 1.e-6f, "preview changed distant terrain");
    renderer.cancelAsset(1);
    const auto restored = capture(nullptr);
    check(restored.z == floor.z, "cancelling preview changed floor depth");
    if (terrain && rays) {
        renderer.setDaylight(false);
        renderer.setPointLights(red);
        const auto light = capture("lamp", settle);
        preview(false);
        const auto shaded = capture("shadow", settle);
        renderer.setPointLights({});
        const auto dark = capture("dark", settle);
        // The red lamp casts a shadow to the left of the box onto the floor.
        const auto shadow = light.mean(98,74,0) - shaded.mean(98,74,0);
        const auto lit = shaded.mean(w/2,h/2,0) - dark.mean(w/2,h/2,0);
        std::printf("%s: floor shadow %.1f, red light on mesh %.1f\n", mode.c_str(), shadow, lit);
        check(shadow > 25, "mesh did not shadow the voxel receiver");
        check(lit > 20, "light did not reach the live mesh");
        renderer.cancelAsset(1);
    }
    preview(true);
    const auto alone = capture("alone", settle);
    check(alone.z[edge] == 1 && alone.z[center] == mixed.z[center], "open alone retained base geometry");
    renderer.commitAsset(1);
    pose[3] += 3;
    renderer.transformAsset(1, pose);
    auto waitFor = [&](auto condition) {
        const auto deadline = Clock::now() + 30s;
        while (!condition(capture(nullptr))) {
            check(Clock::now() < deadline, "live edit timed out");
            std::this_thread::sleep_for(1ms);
        }
    };
    waitFor([](const Capture& image) {
        return image.z[center] == 1 && *std::min_element(image.z.begin(), image.z.end()) < 1;
    });
    if (!terrain) {
        pose[0] = 0;
        renderer.transformAsset(1, pose);
        waitFor([](const Capture& image) { return *std::min_element(image.z.begin(), image.z.end()) == 1; });
        pose[0] = 1;
        renderer.transformAsset(1, pose);
        waitFor([](const Capture& image) { return *std::min_element(image.z.begin(), image.z.end()) < 1; });
    }
    renderer.removeAsset(1);
    waitFor([](const Capture& image) { return *std::min_element(image.z.begin(), image.z.end()) == 1; });
    check(vera_validation_errors(renderer.get()) == 0, "validation errors during live preview");
    std::printf("live-mixed %s passed\n", mode.c_str());
}
} // namespace

int main(int argc, char** argv) try {
    check(argc >= 3, "usage: vera-live-mixed-test PACK STAGE [mode [gpu [capture prefix]]]");
    if (argc > 3) {
        run(argv[1], argv[2], argv[3], argc > 4 ? std::stoul(argv[4]) : 0, argc > 5 ? argv[5] : nullptr);
    } else {
        for (auto mode : {"voxel-sparse", "voxel-full", "voxel-raster", "stage-sparse", "stage-raster"})
            run(argv[1], argv[2], mode, 0, nullptr);
    }
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "live-mixed: %s\n", e.what());
    return 1;
}
