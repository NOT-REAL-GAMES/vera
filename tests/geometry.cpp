#include "geometry_cache.hpp"
#include "alpha_tiles.hpp"
#include <limits>
#include <stdexcept>

using namespace vera;

static void expect(bool ok) {
    if (!ok)
        throw std::runtime_error("geometry cache mismatch");
}

static void checkAlphaTiles() {
    using M = assets::Material;
    constexpr auto pixels = AlphaTiles::side * AlphaTiles::side;
    constexpr auto bytes = 3 * AlphaTiles::wordsPerLayer * sizeof(uint32_t) + 4 * pixels;
    assets::Scene scene;
    scene.materials.resize(4);
    for (auto &m : scene.materials)
        m.values[M::alpha_cutoff] = 0;
    auto rejected = [&](uint64_t budget = UINT64_MAX) {
        const auto data = AlphaTiles::build(scene, budget);
        expect(data.table.empty() && data.alpha.empty());
    };
    rejected();
    for (auto i : {1, 3}) {
        auto &m = scene.materials[i].values;
        m[M::alpha_cutoff] = .5f;
        m[M::texture_width] = m[M::texture_height] = AlphaTiles::side;
        m[M::texel_offset] = i == 1 ? 3 : 3 + pixels;
    }
    scene.texels.resize(3 + pixels, 0x7fffffff);
    scene.texels.resize(3 + 2 * pixels, 0x80000000);
    scene.texels[3] = 0xff000000;                             // shared by all four corner tiles
    scene.texels[3 + pixels + 6 * AlphaTiles::side + 64] = 0; // crosses a packed word boundary
    rejected(bytes - 1);
    auto data = AlphaTiles::build(scene, bytes);
    expect(data.table.size() == 3 * AlphaTiles::wordsPerLayer && data.alpha.size() == 2 * pixels);
    expect(data.table[0] == 0 && data.table[1] == 1 && data.table[2] == 0 && data.table[3] == 2);
    expect(data.alpha[0] == 255 && data.alpha[pixels - 1] == 127 && data.alpha[pixels] == 128);
    auto state = [&](uint32_t id, uint32_t x, uint32_t y) {
        const auto word = data.table[data.table[id] * 4096 + y * 16 + (x >> 4)];
        return (word >> (2 * (x & 15))) & 3;
    };
    for (uint32_t y = 0; y < 256; ++y)
        for (uint32_t x = 0; x < 256; ++x) {
            expect(state(1, x, y) == ((x == 0 || x == 255) && (y == 0 || y == 255) ? 2u : 0u));
            expect(state(3, x, y) == (y == 1 && (x == 15 || x == 16) ? 2u : 1u));
        }
    auto &m = scene.materials[3].values;
    for (float offset : {-1.f, .5f, float(4 + pixels), std::numeric_limits<float>::quiet_NaN()}) {
        m[M::texel_offset] = offset;
        rejected();
    }
    m[M::texel_offset] = 3 + pixels;
    m[M::alpha_cutoff] = .25f;
    rejected();
    m[M::alpha_cutoff] = .5f;
    m[M::texture_height] = 512;
    rejected();
    m[M::texture_height] = AlphaTiles::side;
    scene.materials.resize(AlphaTiles::wordsPerLayer + 1, scene.materials[0]);
    rejected();
}

int main() {
    checkAlphaTiles();
    assets::Scene scene;
    scene.vertices = {{{1, 2, 3}, {0, 0, 1}, {0, 0}, 0},
                      {{4, 5, 6}, {0, 0, 1}, {0, .25f}, 1},
                      {{7, 8, 9}, {0, 0, 1}, {.5f, 1.25f}, 1},
                      {{0, 1, 2}, {0, 0, 1}, {-2, 0}, 1},
                      {{0, 0, 0}, {0, 0, 1}, {0, 0}, 2}};
    scene.indices = {0, 0, 0, 3, 2, 1, 3, 2, 1, 1, 2, 3, 0, 0, 0, 3, 2, 1, 0, 0, 0};
    auto map = firstUseMap(scene.vertices.size(), scene.indices);
    expect(map == std::vector<uint32_t>({0, 3, 2, 1, 4}));
    scene.materials.resize(3);
    using M = assets::Material;
    for (auto &m : scene.materials) {
        m.values[M::geometry_opacity] = 1;
        m.values[M::transmission_weight] = 0;
        m.values[M::alpha_cutoff] = 0;
    }
    auto &m = scene.materials[1].values;
    m[M::alpha_cutoff] = .5f;
    m[M::texture_width] = m[M::texture_height] = 1024;
    const auto tags = CompactHit::tags(scene);
    expect(tags.size() == 3);
    const auto &v = scene.vertices[2];
    const auto packed = VisibilityVertex::encode(v);
    expect(packed.position[2] == 9 && packed.material == 1 &&
           glm::unpackHalf2x16(packed.uv) == glm::vec2(v.uv[0], v.uv[1]));
    std::vector<CompactHit> hits(scene.indices.size() / 3);
    CompactHit::fill(hits.data(), scene, scene.indices, tags);
    for (bool dict : {false, true}) {
        auto data = CoverageCache::build(scene, scene.indices, tags, dict, 4096);
        expect(data.size() == (dict ? 19 : 24) && data[0] == 1 && data[1] == 5);
        for (uint32_t i = 0; i < data[1]; ++i) {
            auto id = dict ? ((data[4 + i / 2] >> (16 * (i & 1))) & 65535u) : i;
            auto p = data[2] / 4 + id * 4;
            const auto &hit = hits[data[0] + i];
            if (hit.tag & CompactHit::cutout)
                expect(data[p] == hit.uv[0] && data[p + 1] == hit.uv[1] && data[p + 2] == hit.uv[2] &&
                       data[p + 3] == hit.tag);
            else
                expect(!data[p + 3]);
        }
        expect(CoverageCache::build(scene, scene.indices, tags, dict, data.size() * 4 - 1).empty());
        expect(CoverageCache::build(scene, std::span(scene.indices).first(3), tags, dict, 4096).empty());
    }
    scene.vertices[2].uv[0] = .1234567f;
    expect(CompactHit::tags(scene).empty());
}
