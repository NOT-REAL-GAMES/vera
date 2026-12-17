#include <vera/vera.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {
// Performance reconstructs from 87 x 49. Both sampling grids and their
// compute workgroups have incomplete rows and columns.
constexpr uint32_t width = 261, height = 147, pixels = width * height;
constexpr uint32_t w = (width + 1) / 3, h = (height + 1) / 3;
using Image = std::vector<uint32_t>;
using Renderer = std::unique_ptr<Vera, decltype(&vera_destroy)>;
struct Unsupported {};

void check(bool ok, const char *msg) {
    if (!ok)
        throw std::runtime_error(msg);
}

void reject(const VeraConfig &cfg) {
    Renderer invalid(vera_create(&cfg), vera_destroy);
    check(!invalid && std::strstr(vera_error(), "sparse RT"), "invalid sparse RT configuration accepted");
}

void testOptions(VeraConfig cfg) {
    for (auto flag : {VERA_ENABLE_RT, VERA_RESIDENT, VERA_DEFERRED, VERA_DAYLIGHT}) {
        auto invalid = cfg;
        invalid.flags &= ~flag;
        reject(invalid);
    }
    for (auto flag : {VERA_REFERENCE_RT, VERA_INDEPENDENT_AO, VERA_RESTIR_GI, VERA_RESTIR_FAST,
                      VERA_DENOISE_RT}) {
        auto invalid = cfg;
        invalid.flags |= flag;
        reject(invalid);
    }
    // The sparse lattice keeps its own lamp reservoirs.
    for (auto flag : {VERA_RESTIR_DI, VERA_DI_REFERENCE}) {
        auto invalid = cfg;
        invalid.flags |= VERA_POINT_LIGHTS | flag;
        reject(invalid);
    }
    cfg.temporal = cfg.jitter = 0;
    cfg.scale_percent = 100;
    reject(cfg);
}

void checkFrame(const Image &image, const std::vector<float> &depth) {
    unsigned lo = 255, hi = 0;
    for (auto pixel : image) {
        check((pixel >> 24) == 255, "incomplete KRU output");
        lo = std::min(lo, pixel & 255u);
        hi = std::max(hi, pixel & 255u);
    }
    check(hi - lo > 32, "expected varied lighting in the room");
    for (float z : depth)
        check(std::isfinite(z) && z >= 0 && z <= 1, "invalid depth");
    check(std::ranges::count_if(depth, [](float z) { return z < 1; }) > w * h / 4, "missing room geometry");
}

// Use identical frame indices and jitter after the cut, but build up distinct
// sparse lighting and KRU histories beforehand. Neither history may leak.
constexpr size_t cut = 3;
// Cross a full phase cycle, including the scramble at the cycle boundary.
using Sequence = std::array<Image, cut + 21>;
Sequence run(const VeraConfig &cfg, float start) {
    Renderer renderer(vera_create(&cfg), vera_destroy);
    if (!renderer) {
        for (auto msg : {"ray quer", "Vulkan 1.4 is required", "VK_EXT_mesh_shader", "needs geometryShader",
                         "missing required device features", "GPU index unavailable"})
            if (std::strstr(vera_error(), msg))
                throw Unsupported{};
        throw std::runtime_error(vera_error());
    }
    auto *v = renderer.get();
    check(vera_full_rate_gi(v) == VERA_GI_NONE, "sparse RT incorrectly advertised as full-rate GI");
    auto f = vera_default_frame();
    f.work = VERA_WORLD;
    f.manual_camera = f.capture = 1;
    f.eye[1] = 2;
    f.eye[2] = 5;
    f.target[1] = 1;
    VeraTicket ticket{};
    f.effects = 7;
    check(!vera_render(v, &f, &ticket) && std::strstr(vera_error(), "sparse RT"), "partial mask accepted");
    f.effects = 15;
    f.budget_ms = -1;
    check(!vera_render(v, &f, &ticket) && std::strstr(vera_error(), "sparse RT"), "negative budget accepted");
    f.budget_ms = 0;

    Sequence images;
    const uint32_t sx = (cfg.flags & VERA_SPARSE_5X4) ? 5 : 2, sy = (cfg.flags & VERA_SPARSE_2X2) ? 2 : 4;
    const float rate = float(((w + sx - 1) / sx) * ((h + sy - 1) / sy)) / float(w * h);
    std::vector<float> depth(w * h);
    for (size_t i = 0; i < images.size(); ++i) {
        f.camera_cut = i == 0 || i == cut;
        f.eye[0] = i < cut ? start : .2f;
        auto &image = images[i];
        image.resize(pixels);
        VeraMetrics m{};
        if (!vera_render(v, &f, &ticket) || !vera_wait(v, ticket.value, &m) ||
            !vera_read(v, ticket.value, image.data(), depth.data(), pixels))
            throw std::runtime_error(vera_error());
        check(!m.missing_pages && !m.upload_failures && m.ray_bytes, "incomplete resident RT scene");
        check(std::isfinite(m.gpu_ms) && std::isfinite(m.reconstruction_ms), "non-finite frame metrics");
        for (float r : m.rates)
            check(std::abs(r - rate) < 1e-7f, "unexpected sparse RT sampling rate");
        checkFrame(image, depth);
    }
    // Force both directions of a resize on the same guide. Keep capturing so
    // the new bounds, reprojected history and final resolve are exercised.
    Image resized(pixels);
    auto advance = [&](float budget, bool reset) {
        f.budget_ms = budget;
        f.camera_cut = reset;
        f.eye[0] += .01f;
        VeraMetrics m{};
        if (!vera_render(v, &f, &ticket) || !vera_wait(v, ticket.value, &m) ||
            !vera_read(v, ticket.value, resized.data(), depth.data(), pixels))
            throw std::runtime_error(vera_error());
        checkFrame(resized, depth);
        for (float r : m.rates)
            check(r > 0 && r <= rate && r == m.rates[0], "sparse effects used inconsistent grids");
        return m.rates[0];
    };
    // The 5x4 grid is the overload fallback.
    const float floor = float(((w + 4) / 5) * ((h + 3) / 4)) / float(w * h);
    for (int i = 0; i < 34; ++i)
        advance(.00001f, false);
    check(advance(.00001f, false) == floor, "sparse overload failed to lower ray density");
    check(advance(0, false) == rate, "fixed grid did not restore immediately");
    check(advance(16.67f, true) == rate, "camera cut inherited an old grid");
    check(!vera_validation_errors(v), "Vulkan validation errors");
    return images;
}

Image checkReplay(const VeraConfig &cfg) {
    auto left = run(cfg, -1.f);
    const auto right = run(cfg, 1.f);
    check(left[cut - 1] != right[cut - 1], "camera did not change the room");
    for (size_t i = cut; i < left.size(); ++i)
        check(left[i] == right[i], "pre-cut lighting or KRU history leaked into replay");
    return std::move(left[cut]);
}

void checkColdFill(VeraConfig cfg) {
    // With native, fixed sampling the first frame has neither history nor
    // upscaling to cover a gap. The white box in restir_scene.py presents
    // its sun-facing front at x=35 and the back wall is visible at x=40.
    // Its shaded +X face occupies just x=37, between the frame-zero ray sites.
    cfg.width = w;
    cfg.height = h;
    cfg.scale_percent = 100;
    cfg.temporal = 4;
    cfg.jitter = 0;
    vera::Renderer renderer(cfg);
    auto f = vera_default_frame();
    f.work = VERA_WORLD;
    f.manual_camera = f.capture = f.camera_cut = 1;
    f.effects = 15;
    f.eye[0] = f.target[0] = -.26f;
    f.eye[1] = f.target[1] = 1.f;
    f.eye[2] = 3.5f;
    auto ticket = renderer.render(f);
    auto m = renderer.wait(ticket.value);
    check(!m.missing_pages && !m.upload_failures && m.ray_bytes, "incomplete cold-start scene");
    Image image(w * h);
    std::vector<float> depth(w * h);
    if (!vera_read(renderer.get(), ticket.value, image.data(), depth.data(), w * h))
        throw std::runtime_error(vera_error());
    for (unsigned y = 20; y <= 28; ++y) {
        const unsigned i = y * w + 37;
        check(depth[i - 1] < depth[i] && depth[i] < depth[i + 1] && depth[i + 1] < 1,
              "expected a one-pixel box side between the front and wall");
        unsigned red = image[i] & 255u;
        check(red > 20 && red < 135, "untraced box side is black or leaking direct sunlight");
    }
    check(!vera_validation_errors(renderer.get()), "cold-start validation error");
}

// Sparse night: lamps must light the room, respond to a replaced list and
// follow the adaptive grid without validation errors.
void checkNight(VeraConfig cfg) {
    cfg.flags |= VERA_POINT_LIGHTS;
    vera::Renderer renderer(cfg);
    check(renderer.fullRateGI() == VERA_GI_NONE, "sparse night advertised as full-rate GI");
    auto f = vera_default_frame();
    f.work = VERA_WORLD;
    f.manual_camera = f.capture = 1;
    f.effects = 15;
    f.eye[1] = 2;
    f.eye[2] = 5;
    f.target[1] = 1;
    Image image(pixels);
    std::vector<float> depth(w * h);
    auto settle = [&](float budget) {
        double red = 0, blue = 0;
        for (int i = 0; i < 16; ++i) {
            f.camera_cut = i == 0;
            f.budget_ms = i < 8 ? 0 : budget;
            auto ticket = renderer.render(f);
            auto m = renderer.wait(ticket.value);
            check(!m.missing_pages && !m.upload_failures && m.ray_bytes, "incomplete night scene");
            if (!vera_read(renderer.get(), ticket.value, image.data(), depth.data(), pixels))
                throw std::runtime_error(vera_error());
        }
        for (auto pixel : image) {
            check((pixel >> 24) == 255, "incomplete night output");
            red += pixel & 255u;
            blue += (pixel >> 16) & 255u;
        }
        return std::array{red / pixels, blue / pixels};
    };
    const auto moon = settle(0);
    // One warm lamp exercises the enumerated list.
    const VeraPointLight warm{{.5f, 2.8f, 2}, 9, {8, 3, 1}};
    renderer.setPointLights({&warm, 1});
    const auto one = settle(0);
    check(one[0] > moon[0] + 12, "a warm lamp did not brighten the sparse night room");
    check(one[0] - moon[0] > 1.5 * (one[1] - moon[1]), "lamp color was lost in the sparse resolve");
    // Twelve overlapping lamps use the alias table and reservoir reuse,
    // then the overload fallback changes the lattice under that history.
    std::array<VeraPointLight, 12> lights;
    for (int i = 0; i < int(lights.size()); ++i)
        lights[i] = {
            {float(i % 4) - 1.5f, 2.8f, 1.5f * (i / 4 - 1)}, 9, {i % 2 ? .1f : 1.f, .25f, i % 2 ? 1.f : .1f}};
    renderer.setPointLights(lights);
    const auto many = settle(.00001f);
    check(many[0] > moon[0] + 6 && many[1] > moon[1] + 6, "the light list did not reach the sparse resolve");
    renderer.setPointLights({});
    const auto cleared = settle(0);
    check(std::abs(cleared[0] - moon[0]) < 3 && std::abs(cleared[1] - moon[1]) < 3,
          "cleared lamps left light in the sparse history");
    check(!vera_validation_errors(renderer.get()), "sparse night validation error");
}
} // namespace

int main(int argc, char **argv) try {
    check(argc == 2 || argc == 3, "expected room pack and optional GPU index");
    auto cfg = vera_default_config();
    cfg.scene = argv[1];
    if (argc == 3) {
        auto end = argv[2] + std::strlen(argv[2]);
        auto result = std::from_chars(argv[2], end, cfg.gpu);
        check(result.ec == std::errc{} && result.ptr == end, "invalid GPU index");
    }
    cfg.width = width;
    cfg.height = height;
    cfg.flags =
        VERA_DAYLIGHT | VERA_COMPACT | VERA_DEFERRED | VERA_RESIDENT | VERA_ENABLE_RT | VERA_SPARSE_RT;
    cfg.scale_percent = 33;
    cfg.temporal = cfg.jitter = 1;
    if (std::getenv("VERA_TEST_VALIDATE"))
        cfg.flags |= VERA_VALIDATE;
    // Bare VERA_SPARSE_RT starts at 2x4, the same as the explicit flag.
    testOptions(cfg);
    const auto baseline = checkReplay(cfg);
    checkColdFill(cfg);
    checkNight(cfg);
    {
        // Lamps replace neither the replay guarantee nor the grid checks.
        auto night = cfg;
        night.flags |= VERA_POINT_LIGHTS;
        checkReplay(night);
    }
    for (auto grid : {VERA_SPARSE_2X2, VERA_SPARSE_5X4}) {
        auto other = cfg;
        other.flags |= grid;
        testOptions(other);
        check(checkReplay(other) != baseline, "a different sparse grid produced identical shading");
    }
    auto both = cfg;
    both.flags |= VERA_SPARSE_2X2 | VERA_SPARSE_5X4;
    reject(both);
    cfg.flags &= ~VERA_SPARSE_RT;
    cfg.flags |= VERA_SPARSE_2X4;
    reject(cfg);
    return 0;
} catch (const Unsupported &) {
    return 77;
} catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
