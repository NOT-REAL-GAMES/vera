// Untimed camera playback. Print every fourth native frame as RGBA8.
#include <vera/vera.hpp>
#include <array>
#include <cmath>
#include <cstdio>
#include <string_view>
#include <vector>

using Point = std::array<float, 3>;
struct Shot {
    Point eye, target, endEye, endTarget;
    unsigned seconds;
};
constexpr Shot shots[] = {
    {{-14, 5.3f, 6.7f}, {-2.2f, 3.7f, -1.3f}, {-10, 3.1f, 2.5f}, {-2.2f, 3.45f, -1.3f}, 5},
    {{14.6121f, 4.29315f, -41.8093f},
     {11.4306f, 3.5987f, -32.3543f},
     {12.1121f, 3.29315f, -28.8093f},
     {8.9306f, 2.5987f, -19.3543f},
     6},
    {{61, 4.5f, 44}, {72, 6, 39}, {64, 4.5f, 44}, {73, 7, 38}, 3},
};

int main(int argc, char **argv) try {
    if (argc != 2)
        return 2;
    const bool rt = std::string_view(argv[1]) == "rt";
    auto cfg = vera_default_config();
    cfg.scene = "build/bistro/exterior.vera";
    cfg.flags = VERA_DAYLIGHT | VERA_COMPACT | VERA_DEFERRED | VERA_RESIDENT;
    if (rt)
        cfg.flags |= VERA_ENABLE_RT;
    cfg.temporal = 4;
    cfg.jitter = 1;
    vera::Renderer renderer(cfg);
    auto f = vera_default_frame();
    f.work = VERA_WORLD;
    f.manual_camera = 1;
    f.effects = rt ? 15 : 0;
    std::vector<uint32_t> pixels(cfg.width * cfg.height);
    for (const auto &shot : shots) {
        int frames = int(shot.seconds * 120);
        for (int i = -24; i < frames; ++i) {
            float t = float(std::max(i, 0)) / float(frames - 1);
            for (int k = 0; k < 3; ++k) {
                f.eye[k] = std::lerp(shot.eye[k], shot.endEye[k], t);
                f.target[k] = std::lerp(shot.target[k], shot.endTarget[k], t);
            }
            f.camera_cut = i == -24;
            f.seconds = t * float(shot.seconds);
            f.capture = i >= 0 && (i % 4 == 0);
            auto ticket = renderer.render(f);
            if (!f.capture)
                continue;
            if (!vera_read(renderer.get(), ticket.value, pixels.data(), nullptr, pixels.size()))
                throw std::runtime_error(vera_error());
            auto m = renderer.wait(ticket.value);
            if (m.missing_pages || m.upload_failures)
                throw std::runtime_error("Incomplete scene");
            if (std::fwrite(pixels.data(), 4, pixels.size(), stdout) != pixels.size())
                throw std::runtime_error("Failed frame readback");
        }
    }
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
