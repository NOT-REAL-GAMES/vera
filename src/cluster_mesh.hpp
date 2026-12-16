#pragma once
// Shared spatial meshlets, source triangle matching and guarded position grid.
#include <meshoptimizer.h>
#include <vera/assets.hpp>
#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <numeric>
#include <span>
#include <stdexcept>
#include <vector>
#include <cstring>
#include <chrono>
#include <string_view>
#include <utility>

namespace vera::cluster {
using Timer = std::chrono::steady_clock;
inline double elapsed(Timer::time_point start) {
    return std::chrono::duration<double, std::milli>(Timer::now() - start).count();
}
struct CookTime {
    double preprocess{}, spatial{}, remap{}, quantize{}, verify{};
};

using Positions = std::vector<glm::vec3>;
using Tri = std::array<unsigned, 3>;
struct Batch {
    const char *name;
    std::vector<unsigned> indices;
    std::vector<unsigned> sourceIDs;
    std::vector<meshopt_Meshlet> clusters;
    std::vector<unsigned> local;
    std::vector<unsigned char> micro;
    std::vector<unsigned> remap;
    size_t shared{}, localSeams{};
    double localGap{}, spatialMs{};

    void build(const Positions &points, unsigned cap) {
        auto n = indices.size();
        if (!n)
            return;
        const unsigned minimum = cap / 4;
        // Small CLAS experiments pair equal triangle and vertex budgets.
        // Keep the original 128/256-triangle baselines at 256 vertices.
        const unsigned maxVertices = cap <= 64 ? cap : 256;
        clusters.resize(meshopt_buildMeshletsBound(n, maxVertices, minimum));
        local.resize(n);
        micro.resize(n);
        auto t0 = Timer::now();
        const auto total = meshopt_buildMeshletsSpatial(clusters.data(), local.data(), micro.data(),
                                                        indices.data(), n, &points[0].x, points.size(),
                                                        sizeof(glm::vec3), maxVertices, minimum, cap, .5f);
        spatialMs = elapsed(t0);
        clusters.resize(total);
        // Resolve the reordered triangle list to original IDs, including
        // coincident faces. Corner order and duplicate count must match.
        std::vector<Tri> ordered;
        ordered.reserve(n / 3);
        auto in = [&](size_t i) { return Tri{indices[3 * i], indices[3 * i + 1], indices[3 * i + 2]}; };
        for (const auto &c : clusters) {
            if (c.vertex_count > maxVertices || c.triangle_count > cap)
                throw std::runtime_error("cluster limits exceeded");
            for (unsigned t = 0; t < c.triangle_count; ++t) {
                Tri v;
                for (unsigned j = 0; j < 3; ++j) {
                    unsigned index = micro.at(c.triangle_offset + 3 * t + j);
                    if (index >= c.vertex_count)
                        throw std::runtime_error("invalid microindex");
                    v[j] = local.at(c.vertex_offset + index);
                }
                ordered.push_back(v);
            }
        }
        if (ordered.size() != n / 3)
            throw std::runtime_error("triangle count changed");
        std::vector<unsigned> a(n / 3), b(n / 3);
        std::iota(a.begin(), a.end(), 0u);
        b = a;
        std::stable_sort(a.begin(), a.end(), [&](auto x, auto y) { return in(x) < in(y); });
        std::stable_sort(b.begin(), b.end(), [&](auto x, auto y) { return ordered[x] < ordered[y]; });
        remap.resize(n / 3);
        for (size_t i = 0; i < a.size(); ++i) {
            if (in(a[i]) != ordered[b[i]])
                throw std::runtime_error("triangle order mismatch");
            remap[b[i]] = sourceIDs[a[i]];
        }
    }
    auto vertices(const meshopt_Meshlet &c) const {
        return std::span<const unsigned>(local).subspan(c.vertex_offset, c.vertex_count);
    }
};

using Batches = std::array<Batch, 2>;
inline constexpr double grid14 = 1. / 16384.;
struct Geometry {
    Positions points;
    Batches groups;
};

// Resolve source IDs against the supplied triangle order. A caller may have
// partitioned it for ray tracing. Welding positions never changes the corners
// of the full-precision shading triangles referenced by those IDs.
inline Geometry prepare(const assets::Scene &scene, std::span<const uint32_t> indices) {
    if (scene.vertices.empty() || indices.empty() || indices.size() % 3 || indices.size() > UINT32_MAX ||
        scene.vertices.size() > UINT32_MAX)
        throw std::runtime_error("invalid cluster triangle list");
    std::vector<unsigned> canonical(scene.vertices.size()), dense(scene.vertices.size(), UINT32_MAX);
    meshopt_generatePositionRemap(canonical.data(), scene.vertices[0].position, scene.vertices.size(),
                                  sizeof(vera::assets::Vertex));
    Positions points;
    Batches groups{Batch{"opaque"}, Batch{"cutout"}};
    using M = vera::assets::Material;
    for (size_t t = 0; t < indices.size(); t += 3) {
        const auto &mat = scene.materials.at(scene.vertices.at(indices[t]).material).values;
        if (mat[M::transmission_weight] != 0 || mat[M::geometry_opacity] != 1 || mat[M::alpha_cutoff] < 0)
            throw std::runtime_error("clusters require opaque and deterministic cutout geometry");
        auto &batch = groups[mat[M::alpha_cutoff] != 0];
        batch.sourceIDs.push_back(unsigned(t / 3));
        for (unsigned j = 0; j < 3; ++j) {
            const auto root = canonical.at(indices[t + j]);
            if (dense[root] == UINT32_MAX) {
                auto p = scene.vertices[root].position;
                if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]))
                    throw std::runtime_error("non-finite cluster position");
                dense[root] = unsigned(points.size());
                points.emplace_back(p[0], p[1], p[2]);
            }
            batch.indices.push_back(dense[root]);
        }
    }
    return {std::move(points), std::move(groups)};
}

inline void independentGrid(const Positions &points, Batches &batches) {
    // Counterexample: every cluster normalizes into its own 16-bit AABB.
    // Count shared position copies whose reconstruction disagrees with the
    // first copy, including UV splits and opaque/cutout boundaries.
    std::vector<bool> seen(points.size());
    Positions decoded(points.size());
    for (auto &batch : batches) {
        batch.shared = batch.localSeams = 0;
        batch.localGap = 0;
        for (const auto &c : batch.clusters) {
            glm::dvec3 lo(std::numeric_limits<double>::max()), hi(-lo);
            for (auto i : batch.vertices(c)) {
                lo = glm::min(lo, glm::dvec3(points[i]));
                hi = glm::max(hi, glm::dvec3(points[i]));
            }
            for (auto i : batch.vertices(c)) {
                glm::vec3 p;
                for (int a = 0; a < 3; ++a) {
                    double step = (hi[a] - lo[a]) / 65535;
                    p[a] = float(step ? lo[a] + step * std::round((points[i][a] - lo[a]) / step) : lo[a]);
                }
                if (seen[i]) {
                    ++batch.shared;
                    if (p != decoded[i]) {
                        ++batch.localSeams;
                        batch.localGap =
                            std::max(batch.localGap, glm::distance(glm::dvec3(p), glm::dvec3(decoded[i])));
                    }
                } else {
                    seen[i] = true;
                    decoded[i] = p;
                }
            }
        }
    }
}

struct Face {
    glm::dvec3 normal;
    double area2;
    double longestEdge2;
    Face(glm::vec3 a, glm::vec3 b, glm::vec3 c) {
        auto x = glm::dvec3(b) - glm::dvec3(a), y = glm::dvec3(c) - glm::dvec3(a);
        normal = glm::cross(x, y);
        area2 = glm::length(normal);
        longestEdge2 = std::max({glm::dot(x, x), glm::dot(y, y), glm::dot(x - y, x - y)});
    }
    bool tiny(double step) const {
        // Twice area divided by the longest edge is the shortest altitude.
        return area2 > 0 && area2 * area2 < 16 * step * step * longestEdge2;
    }
    bool unsafe(const Face &other) const {
        if (!area2 || !other.area2)
            return other.area2 != area2;
        // A one-degree deviation limit protects thin, nearly collinear faces.
        return glm::dot(normal, other.normal) < 0.9998476951563913 * area2 * other.area2;
    }
};

struct Stats {
    size_t raw{}, copies{}, unique{}, table{}, exact{}, seams{}, origDegenerate{}, tiny{};
    size_t collapsed{}, flipped{}, shifted{}, finalErrors{}, faces{}, clusters{};
    double maxError{}, squareError{};
};

// Packed storage model: 32-byte cluster header (int3 origin, offsets,
// counts and mode), 3 byte local indices, uint32 source IDs, 3xuint16
// positions. A reserved X of 0xffff redirects the other two words to a
// shared table of float3 exceptions. Oversized clusters use float3 directly.
struct Header {
    glm::ivec3 origin;
    bool full;
};
struct Study {
    const Positions &points;
    const Batches &batches;
    double step;
    Positions decoded;
    std::vector<glm::ivec3> q;
    std::vector<bool> keep;
    std::array<std::vector<Header>, 2> headers;
    std::array<Stats, 2> stats{};
    explicit Study(const Positions &points_, const Batches &batches_, double step_)
        : points(points_), batches(batches_), step(step_), decoded(points.size()), q(points.size()),
          keep(points.size()) {
        for (size_t i = 0; i < points.size(); ++i) {
            auto scaled = glm::round(glm::dvec3(points[i]) / step);
            if (glm::any(glm::greaterThan(glm::abs(scaled), glm::dvec3(INT32_MAX)))) {
                q[i] = glm::ivec3(0); // bounds still visits exact exceptions
                keep[i] = true;
                decoded[i] = points[i];
            } else {
                q[i] = glm::ivec3(scaled);
                decoded[i] = glm::vec3(q[i]) * float(step);
            }
        }
    }
    void bounds() {
        for (int b = 0; b < 2; ++b) {
            const auto &batch = batches[b];
            auto &st = stats[b];
            st.faces = batch.indices.size() / 3;
            st.clusters = batch.clusters.size();
            for (const auto &c : batch.clusters) {
                auto span = batch.vertices(c);
                glm::ivec3 lo(INT32_MAX), hi(INT32_MIN);
                for (auto i : span) {
                    lo = glm::min(lo, q[i]);
                    hi = glm::max(hi, q[i]);
                }
                bool raw = glm::any(glm::greaterThan(glm::dvec3(hi) - glm::dvec3(lo), glm::dvec3(65534)));
                headers[b].push_back({lo, raw});
                if (raw) {
                    for (auto i : span)
                        keep[i] = true;
                    st.raw += span.size();
                }
                st.copies += span.size();
            }
        }
    }
    // Every aliased UV seam, duplicate position and inter-cluster boundary
    // sees the same promoted coordinate. Recheck neighbors after promotion
    // because a mixed snapped/unsnapped triangle may have become unsafe.
    void protect() {
        bool first = true;
        for (;;) {
            bool changes = false;
            for (int b = 0; b < 2; ++b) {
                const auto &idx = batches[b].indices;
                auto &st = stats[b];
                for (size_t t = 0; t < idx.size(); t += 3) {
                    unsigned i = idx[t], j = idx[t + 1], k = idx[t + 2];
                    if (!first && keep[i] && keep[j] && keep[k])
                        continue;
                    Face ref(points[i], points[j], points[k]), out(decoded[i], decoded[j], decoded[k]);
                    if (first) {
                        st.origDegenerate += !ref.area2;
                        st.tiny += ref.tiny(step);
                        st.collapsed += ref.area2 && !out.area2;
                        st.flipped += ref.area2 && out.area2 && glm::dot(ref.normal, out.normal) <= 0;
                        st.shifted += ref.unsafe(out);
                    }
                    if (ref.tiny(step) || ref.unsafe(out)) {
                        changes |= !keep[i] || !keep[j] || !keep[k];
                        keep[i] = keep[j] = keep[k] = true;
                    }
                }
            }
            if (!first && !changes)
                break;
            first = false;
            for (size_t i = 0; i < points.size(); ++i)
                if (keep[i])
                    decoded[i] = points[i];
        }
    }
#if VERA_CLUSTER_DEVICE
    std::vector<unsigned char> encoded;
    void emit(const void *p, size_t n) {
        auto data = static_cast<const unsigned char *>(p);
        encoded.insert(encoded.end(), data, data + n);
    }
#endif
    void verify() {
#if VERA_CLUSTER_DEVICE
        static_assert(sizeof(glm::vec3) == 12);
        size_t headerBytes = (batches[0].clusters.size() + batches[1].clusters.size()) * 32;
        encoded.resize(headerBytes);
        unsigned cursor = 0, base = 0;
#endif
        std::vector<bool> seen(points.size());
        std::vector<unsigned> tableIndex(points.size(), UINT32_MAX);
        Positions fallback;
        for (int b = 0; b < 2; ++b) {
            auto &st = stats[b];
            const auto &batch = batches[b];
            for (size_t j = 0; j < batch.clusters.size(); ++j) {
                auto h = headers[b][j];
#if VERA_CLUSTER_DEVICE
                if (encoded.size() > UINT32_MAX)
                    throw std::runtime_error("diagnostic stream too large");
                encoded.resize((encoded.size() + 3) & ~size_t(3));
                unsigned n = batch.clusters[j].vertex_count;
                unsigned desc[8] = {unsigned(h.origin.x),
                                    unsigned(h.origin.y),
                                    unsigned(h.origin.z),
                                    unsigned(encoded.size()),
                                    base,
                                    n,
                                    unsigned(h.full),
                                    0};
                std::memcpy(encoded.data() + cursor, desc, 32);
                cursor += 32;
                base += n;
#endif
                for (auto i : batch.vertices(batch.clusters[j])) {
                    st.unique += !seen[i];
                    seen[i] = true;
                    st.exact += keep[i];
                    auto original = points[i];
                    auto restored = original;
                    if (!h.full) {
                        std::array<uint16_t, 3> words;
                        if (keep[i]) {
                            auto &offset = tableIndex[i];
                            if (offset == UINT32_MAX) {
                                offset = unsigned(fallback.size());
                                fallback.push_back(original);
                                ++st.table;
                            }
                            words = {65535, uint16_t(offset), uint16_t(offset >> 16)};
                        } else {
                            auto local = q[i] - h.origin;
                            words = {uint16_t(local.x), uint16_t(local.y), uint16_t(local.z)};
                        }
#if VERA_CLUSTER_DEVICE
                        emit(words.data(), 6);
#endif
                        if (words[0] == 65535)
                            restored = fallback.at(unsigned(words[1]) | (unsigned(words[2]) << 16));
                        else
                            restored =
                                glm::vec3(h.origin + glm::ivec3(words[0], words[1], words[2])) * float(step);
                    }
#if VERA_CLUSTER_DEVICE
                    if (h.full)
                        emit(&restored, 12);
#endif
                    if (restored != decoded[i])
                        ++st.seams;
                    double error = glm::distance(glm::dvec3(restored), glm::dvec3(original));
                    st.maxError = std::max(st.maxError, error);
                    st.squareError += error * error;
                }
            }
            const auto &idx = batch.indices;
            for (size_t t = 0; t < idx.size(); t += 3) {
                unsigned i = idx[t], j = idx[t + 1], k = idx[t + 2];
                Face ref(points[i], points[j], points[k]), out(decoded[i], decoded[j], decoded[k]);
                st.finalErrors += ref.unsafe(out);
            }
            if (st.seams || st.finalErrors)
                throw std::runtime_error("protected grid changed shared positions or triangle orientation");
        }
#if VERA_CLUSTER_DEVICE
        encoded.resize((encoded.size() + 3) & ~size_t(3));
        unsigned tableOffset = unsigned(encoded.size());
        for (unsigned pos = 28; pos < headerBytes; pos += 32)
            std::memcpy(encoded.data() + pos, &tableOffset, 4);
        if (!fallback.empty())
            emit(fallback.data(), fallback.size() * 12);
#endif
    }
    void report(unsigned cap) const {
        for (int b = 0; b < 2; ++b) {
            const auto &st = stats[b];
            if (!st.faces)
                continue;
            const auto &batch = batches[b];
            const auto input = st.unique * 12 + st.faces * 12;
            const auto packed =
                st.clusters * 32 + st.faces * (3 + 4) + st.copies * 6 + st.raw * 6 + st.table * 12;
            std::cout << cap << ',' << batch.name << ',' << step * 1000 << ',' << st.faces << ','
                      << st.clusters << ',' << st.unique << ',' << st.copies << ',' << batch.shared << ','
                      << batch.localSeams << ',' << batch.localGap * 1000 << ',' << st.origDegenerate << ','
                      << st.tiny << ',' << st.collapsed << ',' << st.flipped << ',' << st.shifted << ','
                      << st.raw << ',' << st.exact << ',' << st.table << ',' << st.seams << ','
                      << st.finalErrors << ',' << st.maxError * 1000 << ','
                      << std::sqrt(st.squareError / st.copies) * 1000 << ',' << input << ',' << packed
                      << '\n';
        }
    }
};
} // namespace vera::cluster
