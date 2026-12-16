#include "omm.hpp"
#include <iostream>

using namespace vera;
using namespace vera::omm;

// Optional integration check: pass a resident .vera scene (e.g. Bistro).
// Check every entry at the triangle's three vertices and its centroid using
// a separate FP32 bilinear sampler. Unknown entries use the shader unchanged.
static int verifyScene(const char *path) {
    assets::Budgets budget;
    budget.resident = true;
    assets::Stream stream(path, budget);
    const auto s = stream.coarse();
    using M = assets::Material;
    std::vector<std::uint32_t> masked;
    for (size_t i = 0; i < s->indices.size(); i += 3) {
        auto material = s->vertices[s->indices[i]].material;
        if (s->materials[material].values[M::alpha_cutoff] == .5f)
            masked.insert(masked.end(), s->indices.data() + i, s->indices.data() + i + 3);
    }
    auto cooked = cook(*s, masked);
    if (cooked.data.empty())
        return 10;
    size_t unique = cooked.data.size() / bytes;
    std::vector<std::array<size_t, 3>> counts(unique);
    std::array<size_t, 3> total{};
    size_t samples = 0;
    for (size_t t = 0; t < cooked.indices.size(); ++t) {
        const auto index = cooked.indices[t];
        auto &stats = counts.at(index);
        if (stats == std::array<size_t, 3>{}) {
            const auto &a = s->vertices[masked[3 * t]];
            const auto &b = s->vertices[masked[3 * t + 1]];
            const auto &c = s->vertices[masked[3 * t + 2]];
            const size_t start = size_t(s->materials[a.material].values[M::texel_offset]);
            auto sample = [&](float u, float v) {
                ++samples;
                auto axis = [&](unsigned dim) {
                    float x = a.uv[dim] * (1 - u - v) + b.uv[dim] * u + c.uv[dim] * v;
                    return (x - std::floor(x)) * side - .5f;
                };
                float x = axis(0), y = axis(1);
                int ix = int(std::floor(x)), iy = int(std::floor(y));
                auto alpha = [&](int i, int j) {
                    return float(s->texels.at(start + unsigned(i) % side + (unsigned(j) % side) * side) >>
                                 24) /
                           255.f;
                };
                return std::lerp(std::lerp(alpha(ix, iy), alpha(ix + 1, iy), x - ix),
                                 std::lerp(alpha(ix, iy + 1), alpha(ix + 1, iy + 1), x - ix), y - iy) >= .5f;
            };
            for (unsigned y = 0; y < edge; ++y)
                for (unsigned x = 0; x + y < edge; ++x)
                    for (unsigned f = 0; f <= 1 && x + y + f < edge; ++f) {
                        unsigned slot = address(x, y, f, level);
                        auto state = (cooked.data.at(bytes * index + slot / 4) >> (2 * (slot % 4))) & 3;
                        stats.at(state)++;
                        if (state == 2)
                            continue;
                        float u = float(x + f) / edge, v = float(y + f) / edge,
                              step = (f ? -1.f : 1.f) / edge;
                        if (sample(u, v) != state || sample(u + step, v) != state ||
                            sample(u, v + step) != state || sample(u + step / 3, v + step / 3) != state)
                            return 11;
                    }
        }
        for (unsigned i = 0; i < 3; ++i)
            total[i] += stats[i];
    }
    std::cout << "triangles=" << cooked.indices.size() << " unique=" << unique << " transparent=" << total[0]
              << " opaque=" << total[1] << " unknown=" << total[2] << " coverage_checks=" << samples << '\n';
    return 0;
}

int main(int argc, char **argv) {
    // Vk EXT bird curve, subdivision 2. Rows are constant v, cells alternate
    // lower and upper triangle address with increasing u.
    constexpr unsigned level2[] = {0, 1, 2, 7, 8, 9, 10, 3, 4, 5, 6, 11, 14, 13, 12, 15};
    unsigned cursor = 0;
    for (unsigned v = 0; v < 4; ++v)
        for (unsigned u = 0; u + v < 4; ++u)
            for (unsigned flip = 0; u + v + flip < 4 && flip <= 1; ++flip)
                if (address(u, v, flip, 2) != level2[cursor++])
                    return 1;
    std::array<bool, slots> seen{};
    for (unsigned y = 0; y < edge; ++y)
        for (unsigned x = 0; x + y < edge; ++x)
            for (unsigned flip = 0; x + y + flip < edge && flip <= 1; ++flip) {
                auto i = address(x, y, flip, level);
                if (i >= slots || seen[i])
                    return 2;
                seen[i] = true;
            }
    if (std::ranges::find(seen, false) != seen.end())
        return 3;
    assets::Scene scene;
    scene.vertices.resize(3);
    scene.vertices[1].uv[0] = 1;
    scene.vertices[2].uv[1] = 1;
    auto &m = scene.materials.emplace_back();
    using M = assets::Material;
    m.values[M::alpha_cutoff] = .5f;
    m.values[M::texture_width] = m.values[M::texture_height] = side;
    scene.indices = {0, 1, 2, 0, 1, 2, 2, 1, 0};
    scene.texels.resize(side * side);
    for (unsigned i = 0; i < side * side; ++i)
        scene.texels[i] = (i % side) < side / 2 ? 0xff000000u : 0;
    auto test = cook(scene, scene.indices);
    if (test.indices != std::vector<uint32_t>{0, 0, 1} || test.data.size() != 2 * bytes)
        return 4;
    auto read = [&](unsigned u, unsigned v, bool flip) {
        auto micro = address(u, v, flip, level);
        return (test.data[micro / 4] >> (2 * (micro % 4))) & 3;
    };
    if (read(1, 2, false) != 1 || read(22, 2, true) != 0 || read(15, 2, true) != 2 ||
        read(16, 2, false) != 2 || read(0, 1, true) != 2 || read(31, 0, false) != 2)
        return 5;
    scene.vertices[0].uv[0] = -.25f;
    scene.vertices[1].uv[0] = .75f;
    scene.vertices[2].uv[0] = -.25f;
    test = cook(scene, scene.indices);
    if (read(1, 2, false) != 0 || read(22, 2, true) != 1 || read(7, 1, false) != 2 || read(8, 1, true) != 2)
        return 6;
    std::fill(scene.texels.begin(), scene.texels.end(), 0x7f000000u);
    if (!cook(scene, scene.indices).data.empty())
        return 7;
    scene.texels.assign(side * side, 0xff000000u);
    m.values[M::transmission_weight] = .2f;
    if (!cook(scene, scene.indices).data.empty())
        return 8;
    m.values[M::transmission_weight] = 0;
    m.values[M::texel_offset] = 1;
    if (!cook(scene, scene.indices).data.empty())
        return 9;
    if (argc > 1)
        return verifyScene(argv[1]);
    return 0;
}
