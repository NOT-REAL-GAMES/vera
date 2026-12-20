// Verifies vera_set_scene swaps mesh scenes on a live renderer: the device,
// slots and timeline survive, a same-path reload (the engine's in-place
// re-compose) reproduces the capture byte for byte, a different pack renders
// differently, and ray traversal structures tear down and rebuild cleanly.
#include <vera/vera.hpp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <vector>

static void check(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}

int main(int argc, char **argv) try {
    if (argc < 3) {
        std::fprintf(stderr, "usage: scene-reload-test PACK_A PACK_B [gpu]\n");
        return 2;
    }
    constexpr uint32_t width = 320, height = 180;
    const size_t pixels = size_t(width) * height;
    auto c = vera_default_config();
    c.scene = argv[1];
    // RT stays enabled so worlds build traversal structures that the reload
    // must tear down; frames stay raster-only for deterministic captures.
    c.flags |= VERA_ENABLE_RT;
    c.width = width;
    c.height = height;
    if (argc > 3)
        c.gpu = std::strtoul(argv[3], nullptr, 10);
    if (std::getenv("VERA_TEST_VALIDATE"))
        c.flags |= VERA_VALIDATE;
    vera::Renderer renderer(c);

    auto f = vera_default_frame();
    f.work = VERA_WORLD;
    f.effects = 0;
    f.capture = 1;
    f.seconds = 0.25f;
    std::vector<uint32_t> first(pixels), again(pixels), other(pixels);
    auto capture = [&](std::vector<uint32_t> &dst) {
        VeraTicket t{};
        check(vera_render(renderer.get(), &f, &t), vera_error());
        check(vera_wait(renderer.get(), t.value, nullptr), vera_error());
        check(vera_read(renderer.get(), t.value, dst.data(), nullptr, pixels), vera_error());
    };

    capture(first);
    // The engine's live reload: the same path rebuilt in place must be identical.
    renderer.setScene(argv[1]);
    capture(again);
    check(std::memcmp(first.data(), again.data(), pixels * sizeof(uint32_t)) == 0,
          "same-path reload changed the capture");
    // A different pack on the same device must render differently.
    renderer.setScene(argv[2]);
    capture(other);
    check(std::memcmp(first.data(), other.data(), pixels * sizeof(uint32_t)) != 0,
          "scene swap produced an identical capture");
    // Reload the first pack once more; in-flight accounting survives the swaps.
    renderer.setScene(argv[1]);
    capture(again);
    check(std::memcmp(first.data(), again.data(), pixels * sizeof(uint32_t)) == 0,
          "second same-path reload changed the capture");
    check(vera_validation_errors(renderer.get()) == 0, "validation errors after reloads");
    puts("scene reload: same-path and cross-pack swaps passed");
    return 0;
} catch (const std::exception &e) {
    if (std::strstr(e.what(), "ray quer")) // GPUs without ray queries skip
        return 77;
    std::fprintf(stderr, "scene-reload-test: %s\n", e.what());
    return 1;
}
