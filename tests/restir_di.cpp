#include <vera/vera.hpp>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

namespace {
constexpr uint32_t width = 257, height = 137, pixels = width * height;
using Image = std::vector<uint32_t>;
enum Step {
    Fresh,
    Reuse,
    Cut,
    AfterCut,
    Edited,
    AfterEdit,
    ToggleOff,
    ToggleOn,
    ReusedAgain,
    Single,
    SingleAgain,
    Empty,
    Steps
};
struct Sequence {
    std::array<Image, Steps> images;
    uint64_t bytes{};
};
void check(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}

void invalidLights(Vera *v) {
    VeraPointLight bad{{0, 2, 0}, 0, {1, 1, 1}};
    check(!vera_set_point_lights(v, nullptr, 1), "null light array accepted");
    check(!vera_set_point_lights(v, &bad, 1), "zero radius accepted");
    bad.radius = 4;
    bad.intensity[1] = -1;
    check(!vera_set_point_lights(v, &bad, 1), "negative intensity accepted");
    bad.intensity[1] = 1;
    bad.position[0] = std::numeric_limits<float>::quiet_NaN();
    check(!vera_set_point_lights(v, &bad, 1), "nonfinite light position accepted");
}

Sequence run(VeraConfig cfg, unsigned mode) {
    cfg.flags |= mode;
    vera::Renderer renderer(cfg);
    bool fast = cfg.flags & VERA_RESTIR_FAST;
    check(renderer.fullRateGI() == (fast ? VERA_GI_FAST : VERA_GI_SHARED), "unexpected night GI mode");
    if (fast && mode)
        check(renderer.backend().enabled & VERA_CAP_SER_NV, "requested raygen but SER was not enabled");
    invalidLights(renderer.get());
    auto f = vera_default_frame();
    f.work = VERA_WORLD;
    f.manual_camera = f.capture = 1;
    f.effects = 15;
    f.eye[1] = 2;
    f.eye[2] = 5;
    f.target[1] = 1;

    // Twelve overlapping lights with different colors and occlusion in the room.
    std::array<VeraPointLight, 12> lights;
    for (int i = 0; i < int(lights.size()); ++i)
        lights[i] = {
            {float(i % 4) - 1.5f, 2.8f, 1.5f * (i / 4 - 1)}, 9, {i % 2 ? .1f : 1.f, .25f, i % 2 ? 1.f : .1f}};
    const VeraPointLight one{{.5f, 2.8f, 2}, 9, {8, 3, 1}};
    renderer.setPointLights(lights);
    Sequence result;
    auto collect = [&](int i, VeraTicket ticket) {
        auto metrics = renderer.wait(ticket.value);
        check(!metrics.missing_pages && !metrics.upload_failures && metrics.ray_bytes, "incomplete RT scene");
        for (float rate : metrics.rates)
            check(rate == 1, "unexpected change in RT sample rate");
        if (i == Fresh)
            result.bytes = metrics.vram_bytes;
        auto &image = result.images[i];
        image.resize(pixels);
        if (!vera_read(renderer.get(), ticket.value, image.data(), nullptr, pixels))
            throw std::runtime_error(vera_error());
        return metrics.ray_bytes;
    };

    // Waiting on the second ticket covers the first frame's AS build. Record
    // the next frame before collecting the first ticket to test that ordering.
    f.camera_cut = 1;
    const auto first = renderer.render(f);
    f.camera_cut = 0;
    const auto inFlight = collect(Reuse, renderer.render(f));
    f.camera_cut = 1;
    const auto resident = collect(Cut, renderer.render(f));
    const auto building = collect(Fresh, first);
    check(building == inFlight, "in-flight RT allocation metrics changed");
    check(resident < building, "completed RT build retained temporary allocations");

    f.camera_cut = 0;
    for (int i = AfterCut; i < Steps; ++i) {
        if (mode == VERA_RESTIR_DI && (i == ToggleOff || i == ToggleOn))
            renderer.setRestirDI(i == ToggleOn);
        if (i == Edited) {
            for (auto &light : lights)
                std::swap(light.intensity[0], light.intensity[1]);
            renderer.setPointLights(lights);
        } else if (i == Single)
            renderer.setPointLights({&one, 1});
        else if (i == Empty)
            renderer.setPointLights({});
        check(collect(i, renderer.render(f)) == resident, "resident RT allocations changed after build");
    }
    check(!vera_validation_errors(renderer.get()), "validation errors");
    return result;
}

// Allow one RGB8 level of rounding difference between compiled shader variants.
int changed(const Image &a, const Image &b) {
    int count = 0;
    for (uint32_t i = 0; i < pixels; ++i)
        for (int shift : {0, 8, 16})
            if (std::abs(int((a[i] >> shift) & 255) - int((b[i] >> shift) & 255)) > 1) {
                ++count;
                break;
            }
    return count;
}

uint64_t brightness(const Image &image) {
    uint64_t sum = 0;
    for (auto pixel : image)
        sum += (pixel & 255) + ((pixel >> 8) & 255) + ((pixel >> 16) & 255);
    return sum;
}

// Replay identical sampling, cuts and light edits with both histories enabled.
// Keep DI on throughout, including the two steps used by the ordinary DI toggle test.
void checkSer(VeraConfig cfg) {
    cfg.flags |= VERA_RESTIR_DI | VERA_RESTIR_FAST;
    const auto compute = run(cfg, 0);
    check(changed(compute.images[Fresh], compute.images[Reuse]) > 100, "static compute reference");
    for (auto mode : {VERA_RAYGEN, VERA_SER_DIRECTION, VERA_SER_MATERIAL, VERA_SER_BOUNCE,
                      VERA_SER_VALIDATION, VERA_SER_HITS, VERA_SER_STRATUM, VERA_SER_SURFACE}) {
        const auto candidate = run(cfg, mode);
        check(candidate.bytes >= compute.bytes + pixels * 12ull, "missing raygen RGB32 lighting buffer");
        for (int i = 0; i < Steps; ++i) {
            int n = changed(compute.images[i], candidate.images[i]);
            // A small shift across a reprojection or rejection boundary can change
            // a stochastic winner. Enforce a strict reset comparison and separately
            // bound the affected fraction and total error on frames with history.
            const bool reset = i == Fresh || i == Cut || i == Edited || i == Single || i == Empty;
            unsigned error = 0;
            for (unsigned j = 0; j < pixels; ++j)
                for (int shift : {0, 8, 16})
                    error += std::abs(int((compute.images[i][j] >> shift) & 255) -
                                      int((candidate.images[i][j] >> shift) & 255));
            if ((reset && n) || n * 1000u > pixels || error * 100ull > pixels * 3ull) {
                std::fprintf(stderr, "Raygen mode %#x, frame %d: %d pixels differ by more than one level\n",
                             unsigned(mode), i, n);
                throw std::runtime_error("raygen output differs from compute");
            }
        }
    }
}

// In restir_scene.py the white wall faces +Z at z=-2.9. Looking straight
// down from 40 cm, the entire frustum lands on the floor at y=0, between
// z=-2.17 and -1.63. Both lights are out of range of every primary hit.
void checkIndirectLamp(VeraConfig cfg, bool fast) {
    cfg.flags |= VERA_RESTIR_DI;
    if (fast)
        cfg.flags |= VERA_RESTIR_FAST;
    // The red light reaches only the offscreen wall. The second light also
    // reaches that wall, but is enclosed by the white box centered at z=-1.
    const VeraPointLight open{{-1.5f, 1.3f, -2.5f}, .9f, {12, 0, 0}};
    const VeraPointLight enclosed{{-1.5f, 2.1f, -1.35f}, 1.95f, {12, 0, 0}};
    auto capture = [&](bool enabled) {
        vera::Renderer renderer(cfg);
        check(renderer.fullRateGI() == (fast ? VERA_GI_FAST : VERA_GI_SHARED), "unexpected night GI mode");
        auto f = vera_default_frame();
        f.work = VERA_WORLD;
        f.manual_camera = f.capture = 1;
        f.effects = 15;
        f.eye[0] = f.target[0] = -1.5f;
        f.eye[1] = .4f;
        f.eye[2] = f.target[2] = -1.9f;
        std::array<Image, 3> images;
        for (size_t i = 0; i < images.size(); ++i) {
            if (enabled && i != 1)
                renderer.setPointLights({i == 0 ? &open : &enclosed, 1});
            else if (i == 2)
                renderer.setPointLights({});
            // A light edit must invalidate the old GI path without a camera cut.
            f.camera_cut = i == 0;
            auto ticket = renderer.render(f);
            auto m = renderer.wait(ticket.value);
            check(!m.missing_pages && !m.upload_failures && m.ray_bytes,
                  "incomplete indirect lighting scene");
            images[i].resize(pixels);
            if (!vera_read(renderer.get(), ticket.value, images[i].data(), nullptr, pixels))
                throw std::runtime_error(vera_error());
        }
        check(!vera_validation_errors(renderer.get()), "indirect lamp validation error");
        return images;
    };
    // Separate runs keep the same stochastic directions and frame indices.
    // Near the center, the near-vertical reflection lobe misses the lit patch.
    const auto dark = capture(false), lit = capture(true);
    for (int frame : {0, 1}) {
        int brighter = 0;
        for (unsigned y = height / 2 - 20; y <= height / 2 + 20; ++y)
            for (unsigned x = width / 2 - 50; x <= width / 2 + 50; ++x) {
                unsigned i = y * width + x;
                brighter += (lit[frame][i] & 255) > (dark[frame][i] & 255) + 4;
            }
        check(brighter > 50, "offscreen lamp did not illuminate the floor through diffuse GI");
    }
    check(!changed(dark[2], lit[2]), "enclosed lamp or stale GI history leaked through the opaque box");
}
} // namespace

int main(int argc, char **argv) try {
    bool ser = argc == 3 && !std::strcmp(argv[2], "--ser");
    check(argc == 2 || ser, "expected the generated room pack and optional --ser");
    auto cfg = vera_default_config();
    cfg.scene = argv[1];
    cfg.width = width;
    cfg.height = height;
    cfg.temporal = cfg.jitter = 0;
    cfg.flags =
        VERA_DAYLIGHT | VERA_COMPACT | VERA_DEFERRED | VERA_RESIDENT | VERA_ENABLE_RT | VERA_POINT_LIGHTS;
    if (std::getenv("VERA_TEST_VALIDATE"))
        cfg.flags |= VERA_VALIDATE;
    if (ser) {
        checkSer(cfg);
        return 0;
    }
    auto bad = cfg;
    bad.flags |= VERA_RESTIR_DI | VERA_DI_REFERENCE;
    std::unique_ptr<Vera, decltype(&vera_destroy)> conflict(vera_create(&bad), vera_destroy);
    check(!conflict && std::strstr(vera_error(), "conflicting"), "conflicting DI modes accepted");

    auto base = run(cfg, 0);
    auto di = run(cfg, VERA_RESTIR_DI);
    auto reference = run(cfg, VERA_DI_REFERENCE);
    check(di.bytes == base.bytes + pixels * 2ull * 16, "incorrect DI history size");
    check(reference.bytes == base.bytes, "reference unexpectedly allocated history");
    for (auto i : {Fresh, Cut, Edited, ToggleOff, ToggleOn, Single, SingleAgain, Empty})
        check(!changed(base.images[i], di.images[i]), "unexpected DI reuse on reset or singleton");
    for (auto i : {Reuse, AfterCut, AfterEdit, ReusedAgain})
        check(changed(base.images[i], di.images[i]) > 100, "no meaningful DI reuse");
    for (auto i : {Single, SingleAgain, Empty})
        check(!changed(base.images[i], reference.images[i]) && !changed(di.images[i], reference.images[i]),
              "one or zero lights differ from exact direct lighting");
    check(brightness(di.images[SingleAgain]) > brightness(di.images[Empty]) + 3 * pixels,
          "clearing the point lights had no measurable effect");
    check(changed(base.images[Fresh], reference.images[Fresh]) > 100, "missing many-light sampling");
    checkIndirectLamp(cfg, false);
    checkIndirectLamp(cfg, true);
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    for (auto msg : {"ray quer", "Vulkan 1.4 is required", "VK_EXT_mesh_shader", "GPU index unavailable",
                     "missing required device features", "insufficient night lighting descriptors",
                     "night lighting needs a compatible coherent RT scene and GPU",
                     "hardware invocation reordering unavailable",
                     "ray tracing pipeline or NV invocation reorder extension unavailable",
                     "missing ray tracing pipeline or shader reordering feature"})
        if (std::strstr(e.what(), msg))
            return 77;
    return 1;
}
