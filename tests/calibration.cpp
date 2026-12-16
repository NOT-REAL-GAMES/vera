#include <vera/vera.hpp>
#include <vector>
#include <filesystem>
#include <cstdio>
#include <fstream>
#include <cstdlib>

namespace fs = std::filesystem;
static void check(bool result, const char *message) {
    if (!result)
        throw std::runtime_error(message);
}

int main(int argc, char **argv) try {
    if (argc != 2)
        return 1;
    fs::path folder = fs::path(argv[1]) / "test-calibration";
    fs::create_directories(folder);
    auto cache = (folder / "calibration.vkc").string();
    auto c = vera_default_config();
    c.width = 384;
    c.height = 216;
    c.flags = VERA_ENABLE_OBJECTS;
    if (std::getenv("VERA_TEST_VALIDATE"))
        c.flags |= VERA_VALIDATE;
    c.cache_path = cache.c_str();
    auto files = [&]() {
        std::vector<fs::path> hits;
        for (auto &p : fs::directory_iterator(folder))
            if (p.path().filename().string().starts_with("calibration.vkc.grid1."))
                hits.push_back(p.path());
        return hits;
    };
    for (auto &p : files())
        fs::remove(p);
    VeraFrame f = vera_default_frame();
    f.path = VERA_AUTO;
    auto tick = [&](vera::Renderer &r) {
        auto t = r.render(f);
        auto m = r.wait(t.value);
        auto repeat = r.wait(t.value);
        check(m.calibration_samples == repeat.calibration_samples,
              "duplicate collection changed sample count");
        check(m.gpu_ms > 0 && m.selected_path < 4, "bad path or missing GPU timing");
        return m;
    };
    {
        vera::Renderer r(c);
        check(tick(r).calibration_samples == 0, "sampled without idle permission");
        f.allow_calibration = 1;
        for (unsigned i = 0; i < 6; i++)
            tick(r);
        f.allow_calibration = 0;
        check(tick(r).calibration_samples == 6, "interrupted calibration changed count");
        check(!vera_validation_errors(r.get()), "validation failed");
    }
    check(files().empty(), "partial profile cached");
    unsigned selected{};
    {
        vera::Renderer r(c);
        f.allow_calibration = 1;
        for (unsigned i = 0; i < 60; i++)
            check(tick(r).calibration_samples == i + 1, "missing calibration trial");
        f.allow_calibration = 0;
        selected = tick(r).selected_path;
        f.work = VERA_PATCHES;
        check(tick(r).calibration_samples == 0, "cross-workload cache hit");
        check(!vera_validation_errors(r.get()), "validation failed");
    }
    f.work = VERA_SINGLE;
    {
        vera::Renderer r(c);
        auto m = tick(r);
        check(m.calibration_samples == 60 && m.selected_path == selected, "winner lost");
    }
    for (auto &p : files())
        std::ofstream(p) << "stale 999\n";
    vera::Renderer r(c);
    check(tick(r).calibration_samples == 0, "invalid cache accepted");
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
