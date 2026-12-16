#include "cluster_data.hpp"
#include <glm/glm.hpp>
#include "hit_cache.hpp"
#include <vera/assets.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

using namespace vera;

namespace {
void check(bool valid) {
    if (!valid)
        throw std::runtime_error("invalid cluster stream");
}

void verifyHitOrder() {
    using M = assets::Material;
    assets::Scene scene;
    scene.materials.resize(2);
    scene.materials[0].values[M::alpha_cutoff] = 0;
    auto &mask = scene.materials[1].values;
    mask[M::alpha_cutoff] = .5f;
    mask[M::texture_width] = mask[M::texture_height] = 1024;
    scene.vertices = {{{0, 0, 0}, {1, 0, 0}, {0, 0}, 0},
                      {{1, 0, 0}, {0, 1, 0}, {.5f, 0}, 0},
                      {{0, 1, 0}, {0, 0, 1}, {0, 1}, 0},
                      {{0, 0, 0}, {-1, 0, 0}, {-1, 1}, 1},
                      {{0, 0, 1}, {0, -1, 0}, {1, .25f}, 1},
                      {{0, 1, 0}, {0, 0, -1}, {0, .5f}, 1}};
    scene.indices = {3, 4, 5, 0, 1, 2, 2, 1, 0};
    // Distinguish the upload order from the asset order. A three-cycle
    // distinguishes destination-to-source lookup from its inverse.
    const uint32_t uploaded[] = {0, 1, 2, 2, 1, 0, 3, 4, 5};
    const uint32_t order[] = {2, 0, 1};
    auto tags = CompactHit::tags(scene);
    check(tags.size() == 2 && (tags[1] & CompactHit::cutout));
    for (bool geometric : {false, true}) {
        CompactHit reference[3]{}, reordered[3]{};
        CompactHit::fill(reference, scene, uploaded, tags, geometric);
        CompactHit::fill(reordered, scene, uploaded, tags, geometric, order);
        check(reordered[0].tag == tags[1] && reordered[1].tag == tags[0]);
        check((reordered[1].geometricNormal != reordered[2].geometricNormal) == geometric);
        for (size_t i = 0; i < 3; ++i)
            check(std::memcmp(&reordered[i], &reference[order[i]], sizeof(CompactHit)) == 0);
    }
}

void verifyHybrid() {
    using M = assets::Material;
    assets::Scene scene;
    scene.materials.resize(2);
    scene.materials[0].values[M::alpha_cutoff] = 0;
    scene.materials[1].values[M::alpha_cutoff] = .5f;
    // The shared edge has distinct vertex IDs, UVs and material assignments.
    scene.vertices = {{{.12345f, 0, 0}, {}, {0, 0}, 0}, {{.12345f, 1, 0}, {}, {0, 1}, 0},
                      {{-1, 0, 0}, {}, {1, 0}, 0},      {{.12345f, 0, 0}, {}, {1, 1}, 1},
                      {{.12345f, 1, 0}, {}, {1, 0}, 1}, {{1.23456f, 0, 0}, {}, {0, 0}, 1}};
    scene.indices = {3, 5, 4, 0, 1, 2};
    const uint32_t upload[] = {0, 1, 2, 3, 5, 4};
    const std::span<const uint32_t> ordered(upload);
    auto split = clusterCutoutStart(scene, ordered);
    check(split == 1);
    auto exact = ordered.first(3 * split), masked = ordered.subspan(3 * split);
    auto grid = makeClusters(scene, masked, 64, true, exact);
    check(grid.ranges.size() == 1 && !grid.ranges[0].opaque);
    check(grid.source.size() == 1 && grid.source[0] == 0);
    check(grid.xyz.at(3 * grid.indices.at(0)) == .12345f);
    check(grid.xyz.at(3 * grid.indices.at(2)) == .12345f);
    check(grid.xyz.at(3 * grid.indices.at(1)) != 1.23456f);

    auto invalid = [&](std::span<const uint32_t> indices) {
        try {
            (void)clusterCutoutStart(scene, indices);
        } catch (const std::runtime_error &) {
            return;
        }
        throw std::runtime_error("invalid hybrid partition accepted");
    };
    invalid({});
    invalid(ordered.first(5));
    invalid(exact);
    invalid(masked);
    invalid(scene.indices);
    const uint32_t interleaved[] = {0, 1, 2, 3, 5, 4, 0, 1, 2};
    invalid(interleaved);
    const uint32_t mixed[] = {0, 1, 3, 3, 5, 4};
    invalid(mixed);
    auto &mat = scene.materials[1].values;
    mat[M::alpha_cutoff] = -1;
    invalid(ordered);
    mat[M::alpha_cutoff] = .5f;
    mat[M::geometry_opacity] = .9f;
    invalid(ordered);
    mat[M::geometry_opacity] = 1;
    mat[M::transmission_weight] = .5f;
    invalid(ordered);
}

void verify(const assets::Scene &scene, std::span<const uint32_t> order, unsigned cap) {
    auto raw = makeClusters(scene, order, cap, false);
    auto grid = makeClusters(scene, order, cap, true);
    if (order.empty())
        order = scene.indices;
    check(raw.ranges.size() == grid.ranges.size() && raw.source == grid.source &&
          raw.indices == grid.indices && raw.indices.size() == order.size());
    std::vector<bool> visited(order.size() / 3);
    size_t face = 0, base = 0;
    for (size_t r = 0; r < raw.ranges.size(); ++r) {
        auto range = raw.ranges[r], q = grid.ranges[r];
        check(range.opaque == q.opaque && range.vertices == q.vertices && range.triangles == q.triangles);
        check(range.triangles && range.triangles <= cap);
        const unsigned maxVertices = cap <= 64 ? cap : 256;
        check(range.vertices && range.vertices <= std::min(maxVertices, 3 * range.triangles));
        for (unsigned i = 0; i < range.triangles; ++i, ++face) {
            auto id = raw.source.at(face);
            check(!visited.at(id));
            visited[id] = true;
            for (unsigned k = 0; k < 3; ++k) {
                const auto &src = scene.vertices.at(order[3 * id + k]);
                check(range.opaque == (src.material == 0));
                const auto local = raw.indices.at(3 * face + k);
                check(local < range.vertices);
                for (unsigned a = 0; a < 3; ++a) {
                    auto p = 3 * (base + local) + a;
                    check(raw.xyz.at(p) == src.position[a]);
                    check(std::abs(grid.xyz.at(p) - src.position[a]) <= .5f / 16384);
                    // A very thin masked face pins the shared X coordinate
                    // in the opaque group too, across a UV split.
                    if (src.position[0] == .12345f && src.position[1] == 0)
                        check(grid.xyz.at(p) == src.position[a]);
                }
            }
        }
        base += range.vertices;
    }
    check(face == visited.size() && face == raw.source.size() && 3 * base == raw.xyz.size() &&
          grid.xyz.size() == raw.xyz.size());
}
} // namespace

int main() {
    verifyHitOrder();
    verifyHybrid();
    assets::Scene scene;
    scene.materials.resize(2);
    scene.materials[0].values[assets::Material::alpha_cutoff] = 0;
    scene.materials[1].values[assets::Material::alpha_cutoff] = .5f;
    auto add = [&](float x, float y, uint32_t material) {
        scene.indices.push_back(uint32_t(scene.vertices.size()));
        scene.vertices.push_back({{x, y, 0}, {0, 0, 1}, {float(material), y}, material});
    };
    // Deliberately coincident faces, reversed winding and one degenerate.
    for (unsigned i = 0; i < 350; ++i) {
        float x = .12345f + float(i % 45) * .01f;
        add(x, 0, 0);
        add(x + .05f, 0, 0);
        add(x, i == 0 ? 0.f : i % 2 ? .01f : -.01f, 0);
    }
    // Disconnected faces force the vertex limit before the triangle cap.
    for (unsigned i = 0; i < 91; ++i) {
        float x = 1.f + float(i) * .01f;
        add(x, 0, 0);
        add(x + .005f, 0, 0);
        add(x, .005f, 0);
    }
    add(.12345f, 0, 1);
    add(.22345f, 0, 1);
    add(.12345f, .000001f, 1);
    // Put masked faces first to detect accidentally using scene-space IDs.
    auto ordered = scene.indices;
    std::rotate(ordered.begin(), ordered.end() - 3, ordered.end());
    for (unsigned cap : {32u, 64u, 128u, 256u}) {
        verify(scene, ordered, cap);
        verify(scene, {}, cap);
    }
    bool rejected = false;
    try {
        (void)makeClusters(scene, ordered, 96, false);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    check(rejected);
    scene.materials[1].values[assets::Material::transmission_weight] = .5f;
    try {
        (void)makeClusters(scene, ordered, 128, true);
    } catch (const std::runtime_error &) {
        return 0;
    }
    throw std::runtime_error("transmission geometry accepted");
}
