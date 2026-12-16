#include <vera/vera.hpp>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

void check(bool ok, const char *msg) {
    if (!ok)
        throw std::runtime_error(msg);
}
int main(int argc, char **argv) try {
    if (argc != 2)
        return 1;
    auto c = vera_default_config();
    c.scene = argv[1];
    c.flags |= VERA_ENABLE_RT;
    c.width = 640;
    c.height = 360;
    if (std::getenv("VERA_TEST_VALIDATE"))
        c.flags |= VERA_VALIDATE;
    Vera *raw = vera_create(&c);
    if (!raw) {
        if (std::strstr(vera_error(), "ray quer"))
            return 77;
        throw std::runtime_error(vera_error());
    }
    std::unique_ptr<Vera, decltype(&vera_destroy)> renderer(raw, vera_destroy);
    auto f = vera_default_frame();
    f.work = VERA_WORLD;
    f.effects = 15;
    f.seconds = 24;
    f.minimum[1] = .5f;
    f.maximum[2] = .625f;
    auto advance = [&]() {
        VeraTicket t{};
        VeraMetrics m{};
        if (!vera_render(raw, &f, &t) || !vera_wait(raw, t.value, &m))
            throw std::runtime_error(vera_error());
        for (int i = 0; i < 4; ++i) {
            if (f.effects & (1 << i))
                check(m.rates[i] >= f.minimum[i] && m.rates[i] <= f.maximum[i],
                      "rate outside configured range");
            else
                check(m.rates[i] == 0, "disabled effect has a nonzero rate");
        }
        double sum = m.ray_build_ms + m.setup_ms + m.visibility_ms + m.lighting_ms + m.glass_ms +
                     m.reconstruction_ms + m.delivery_ms;
        check(m.gpu_ms > 0 && std::abs(sum - m.gpu_ms) < 1e-6, "invalid pass timestamps");
        check(!m.upload_failures, "failed upload");
        return m;
    };
    for (int i = 0; i < 5; ++i)
        advance();
    f.budget_ms = .00001f;
    VeraMetrics last{};
    for (int i = 0; i < 12; ++i)
        last = advance();
    for (int i = 0; i < 4; ++i)
        check(last.rates[i] == f.minimum[i], "floor not reached under sustained overload");
    f.priority[3] = 10;
    f.budget_ms = 1000;
    bool restored = false;
    for (int i = 0; i < 45; ++i) {
        last = advance();
        if (last.rates[3] > f.minimum[3]) {
            check(last.rates[0] == f.minimum[0], "priority ignored");
            restored = true;
            break;
        }
    }
    check(restored, "no recovery");
    f.budget_ms = 0;
    for (unsigned mask = 0; mask <= 15; ++mask) {
        f.effects = mask;
        last = advance();
        for (int i = 0; i < 4; ++i)
            if (mask & (1u << i))
                check(last.rates[i] == f.maximum[i], "fixed mode changed quality");
    }
    check(!vera_validation_errors(raw), "validation errors");
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
