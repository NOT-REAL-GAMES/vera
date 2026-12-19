// Point lights in a voxel world: no crash, visible light at the lamp, and the
// day/night switch. With --pack FILE the same checks run on a mesh pack that
// has no compact ray hits, where the fragment shaders carry the lights.
// Usage: vera-voxel-lights-test [--pack FILE] [gpu index] [image prefix]
#include <vera/vera.hpp>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
constexpr uint32_t width = 320, height = 180;
struct Unsupported {};
using Renderer = std::unique_ptr<Vera, decltype(&vera_destroy)>;
using Image = std::vector<uint32_t>;
std::string prefix;

void check(bool ok, const std::string &msg) {
    if (!ok)
        throw std::runtime_error(msg);
}

Renderer create(const VeraConfig &cfg) {
    Renderer renderer(vera_create(&cfg), vera_destroy);
    if (!renderer) {
        for (auto msg : {"ray quer", "Vulkan 1.4 is required", "VK_EXT_mesh_shader", "needs geometryShader",
                         "missing required device features", "GPU index unavailable"})
            if (std::strstr(vera_error(), msg))
                throw Unsupported{};
        throw std::runtime_error(vera_error());
    }
    return renderer;
}

void save(const Image &image, const std::string &name) {
    if (prefix.empty())
        return;
    std::ofstream out(prefix + name + ".ppm", std::ios::binary);
    out << "P6\n" << width << ' ' << height << "\n255\n";
    for (auto p : image)
        out.put(char(p & 255)).put(char((p >> 8) & 255)).put(char((p >> 16) & 255));
}

struct Capture {
    Image image;
    std::vector<float> depth;
};
Capture render(Vera *v, const VeraCamera &camera, unsigned frames) {
    auto f = vera_default_frame();
    f.work = VERA_WORLD;
    f.effects = 15;
    f.manual_camera = 1;
    std::copy_n(camera.eye, 3, f.eye);
    std::copy_n(camera.target, 3, f.target);
    for (int i = 0; i < 4; ++i)
        f.minimum[i] = f.maximum[i] = 1;
    Capture c{Image(width * height), std::vector<float>(width * height)};
    for (unsigned i = 0; i < frames; ++i) {
        f.camera_cut = i == 0;
        f.capture = i + 1 == frames;
        f.seconds = float(i) / 60;
        VeraTicket ticket{};
        check(vera_render(v, &f, &ticket), vera_error());
        check(vera_wait(v, ticket.value, nullptr), vera_error());
        if (f.capture)
            check(vera_read(v, ticket.value, c.image.data(), c.depth.data(), c.image.size()), vera_error());
    }
    check(vera_validation_errors(v) == 0, "Vulkan validation errors");
    return c;
}

// Mean red, green and blue of the middle fifth of the image.
struct Color {
    double r = 0, g = 0, b = 0;
    double luma() const { return .2126 * r + .7152 * g + .0722 * b; }
};
Color center(const Image &image) {
    Color c;
    unsigned n = 0;
    for (uint32_t y = height * 2 / 5; y < height * 3 / 5; ++y)
        for (uint32_t x = width * 2 / 5; x < width * 3 / 5; ++x, ++n) {
            auto p = image[y * width + x];
            c.r += p & 255;
            c.g += (p >> 8) & 255;
            c.b += (p >> 16) & 255;
        }
    return {c.r / n, c.g / n, c.b / n};
}
double mean(const Image &image) {
    double sum = 0;
    for (auto p : image)
        sum += (p & 255) + ((p >> 8) & 255) + ((p >> 16) & 255);
    return sum / (3.0 * image.size());
}

bool pack = false;
void run(VeraConfig cfg, const char *name, unsigned frames) {
    auto renderer = create(cfg);
    auto *v = renderer.get();
    VeraCamera camera{};
    check(vera_route_camera(v, 0, &camera), vera_error());
    check(camera.vertical_fov == 68 && std::isfinite(camera.eye[0] + camera.target[0]) &&
              (camera.eye[0] != camera.target[0] || camera.eye[2] != camera.target[2]),
          "invalid route camera");
    if (pack) {
        // Look at the white back wall of the test room, away from the glass.
        const float eye[3] = {.5f, 1.6f, 4.5f}, target[3] = {.5f, 1.8f, -3};
        std::copy_n(eye, 3, camera.eye);
        std::copy_n(target, 3, camera.target);
    }

    // Find the surface in the middle of the view and hang a red lamp in front of it.
    check(vera_set_daylight(v, 0), vera_error());
    const auto dark = render(v, camera, frames);
    const float d = dark.depth[(height / 2) * width + width / 2];
    check(d > 0 && d < 1, "the route camera should look at terrain");
    const double nearPlane = camera.near_plane, farPlane = camera.far_plane;
    const double distance = nearPlane * farPlane / (farPlane - double(d) * (farPlane - nearPlane));
    double forward[3], length = 0;
    for (int i = 0; i < 3; ++i) {
        forward[i] = double(camera.target[i]) - camera.eye[i];
        length += forward[i] * forward[i];
    }
    length = std::sqrt(length);
    VeraPointLight lamp{};
    for (int i = 0; i < 3; ++i)
        lamp.position[i] = float(camera.eye[i] + forward[i] / length * std::max(.5, distance - 1.5));
    lamp.radius = 14;
    // The room's white wall saturates under the lamp that suits dark terrain.
    lamp.intensity[0] = pack ? 30 : 220;
    lamp.intensity[1] = lamp.intensity[2] = pack ? 1 : 8;

    check(vera_set_point_lights(v, &lamp, 1), vera_error());
    const auto lit = render(v, camera, frames);
    save(dark.image, std::string(name) + "-night");
    save(lit.image, std::string(name) + "-night-lamp");
    const auto a = center(dark.image), b = center(lit.image);
    std::printf("%s night center rgb %.1f %.1f %.1f -> %.1f %.1f %.1f\n", name, a.r, a.g, a.b, b.r, b.g, b.b);
    check(b.r > a.r + 25 && (b.r - a.r) > 2 * (b.b - a.b), std::string(name) + ": the lamp should redden the surface");

    // Daylight keeps the sun and sky and still shows the lamp.
    check(vera_set_daylight(v, 1), vera_error());
    const auto sunlit = render(v, camera, frames);
    check(vera_set_point_lights(v, nullptr, 0), vera_error());
    const auto day = render(v, camera, frames);
    save(day.image, std::string(name) + "-day");
    save(sunlit.image, std::string(name) + "-day-lamp");
    const auto c = center(day.image), e = center(sunlit.image);
    std::printf("%s day center rgb %.1f %.1f %.1f -> %.1f %.1f %.1f, mean %.1f (night %.1f)\n", name, c.r, c.g,
                c.b, e.r, e.g, e.b, mean(day.image), mean(dark.image));
    check(mean(day.image) > 1.5 * mean(dark.image) + 8, std::string(name) + ": daylight should be much brighter");
    check(e.r > c.r + 6 && (e.r - c.r) > (e.b - c.b) + 4,
          std::string(name) + ": the lamp should still show in daylight");

    // Removing the lamp restores the unlit night image's level.
    check(vera_set_daylight(v, 0), vera_error());
    const auto again = render(v, camera, frames);
    check(std::abs(center(again.image).luma() - a.luma()) < 4, std::string(name) + ": lamp light persisted");
}
} // namespace

int main(int argc, char **argv) try {
    auto cfg = vera_default_config();
    cfg.width = width;
    cfg.height = height;
    cfg.scene = "voxels:1337";
    if (argc > 2 && !std::strcmp(argv[1], "--pack")) {
        pack = true;
        cfg.scene = argv[2];
        argv += 2;
        argc -= 2;
    }
    if (argc > 1) {
        auto end = argv[1] + std::strlen(argv[1]);
        auto result = std::from_chars(argv[1], end, cfg.gpu);
        check(result.ec == std::errc{} && result.ptr == end, "expected a GPU index");
    }
    if (argc > 2)
        prefix = argv[2];
    const uint32_t base = VERA_ENABLE_RT | VERA_DEFERRED | VERA_RESIDENT | VERA_DAYLIGHT;

    // Without the flag the call is refused instead of crashing.
    {
        auto plain = cfg;
        plain.flags = base;
        auto renderer = create(plain);
        VeraPointLight lamp{{0, 4, 0}, 8, {10, 10, 10}};
        check(!vera_set_point_lights(renderer.get(), &lamp, 1) && std::strstr(vera_error(), "not enabled"),
              "point lights accepted without VERA_POINT_LIGHTS");
        check(!vera_set_daylight(renderer.get(), 1), "daylight control accepted without VERA_POINT_LIGHTS");
    }
    {
        auto invalid = cfg;
        invalid.flags = base | VERA_POINT_LIGHTS | VERA_RESTIR_DI;
        Renderer refused(vera_create(&invalid), vera_destroy);
        check(!refused && std::strstr(vera_error(), pack ? "compact ray hits" : "voxel worlds"),
              "unsupported DI variant accepted");
    }

    auto full = cfg;
    full.flags = base | VERA_POINT_LIGHTS;
    run(full, "full", 3);
    full.temporal = 4;
    full.jitter = 1;
    run(full, "full-kru", 12);
    if (pack) {
        // Sparse RT itself needs compact hits, so this proves the pack took the fragment path.
        auto sparse = cfg;
        sparse.flags = base | VERA_POINT_LIGHTS | VERA_SPARSE_RT;
        sparse.temporal = 2;
        Renderer refused(vera_create(&sparse), vera_destroy);
        check(!refused && std::strstr(vera_error(), "compact ray hits"), "the pack has compact ray hits");
        std::puts("fragment-lights passed");
        return 0;
    }

    auto sparse = cfg;
    sparse.flags = base | VERA_POINT_LIGHTS | VERA_SPARSE_RT;
    sparse.temporal = 2;
    sparse.jitter = 1;
    sparse.scale_percent = 100;
    run(sparse, "sparse", 24);
    for (auto grid : {VERA_SPARSE_2X2, VERA_SPARSE_5X4}) {
        auto other = sparse;
        other.flags |= grid;
        run(other, grid == VERA_SPARSE_2X2 ? "sparse-2x2" : "sparse-5x4", 24);
    }
    std::puts("voxel-lights passed");
    return 0;
} catch (const Unsupported &) {
    return 77;
} catch (const std::exception &e) {
    std::fprintf(stderr, "voxel-lights failed: %s\n", e.what());
    return 1;
}
