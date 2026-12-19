#pragma once
#include "core.hpp"
#include <bit>
#include <glm/glm.hpp>
#include <glm/gtc/type_ptr.hpp>

namespace vera {
// One immutable buffer per light-list revision. Each cell keeps all overlapping
// lights, plus a Walker alias table for constant-cost draws. The reference path
// enumerates the same list without sampling. Offsets in the GPU header are bytes.
struct LightGrid {
    using Word = uint32_t;
    using Vec = glm::vec3;
    using Cell = glm::ivec3;
    static Word bits(float v) { return std::bit_cast<Word>(v); }
#if VERA_OPT_ALIAS
    static constexpr bool packAliases = true;
#else
    static constexpr bool packAliases = false;
#endif
    // Positions are stored relative to anchor. A scene whose shading space is
    // not the world (camera-relative voxel worlds) keeps its lights precise by
    // anchoring near them and adding the per-frame offset in the shader.
    static std::vector<Word> build(std::span<const VeraPointLight> lights, uint64_t maxBytes,
                                   bool packed = packAliases, glm::dvec3 anchor = glm::dvec3(0)) {
        require(lights.size() <= 65535, "too many lights");
        const auto place = [&](const VeraPointLight &l) {
            return Vec(glm::dvec3(l.position[0], l.position[1], l.position[2]) - anchor);
        };
        Vec low(1e20f), high(-1e20f);
        for (auto &l : lights) {
            for (int i = 0; i < 3; ++i)
                require(std::abs(l.position[i]) <= 1e7f && l.intensity[i] >= 0 && l.intensity[i] <= 1e10f,
                        "invalid point light position or intensity");
            require(l.radius >= .001f && l.radius <= 1e6f, "invalid light radius");
            Vec p = place(l);
            low = glm::min(low, p - l.radius);
            high = glm::max(high, p + l.radius);
        }
        if (lights.empty())
            low = high = Vec(0);
        float step = 2;
        Cell dim;
        // Coarsen instead of truncating overlap lists in sprawling or dense scenes.
        const auto capacity = std::min<uint64_t>(maxBytes, UINT32_MAX) / 4;
        const auto first = 8 + 8 * lights.size();
        require(capacity >= first + 2 + 4 * lights.size(), "light grid exceeds scene budget");
        auto flatten = [&](Cell a) { return a.x + dim.x * (a.y + dim.y * a.z); };
        std::vector<std::vector<Word>> buckets;
        size_t words;
        for (;; step *= 2) {
            dim = Cell(glm::floor((high - low) / step)) + 1;
            double cells = double(dim.x) * dim.y * dim.z;
            if (cells > 524288 || first + cells * 2 > capacity)
                continue;
            words = first + size_t(cells) * 2;
            buckets.clear();
            buckets.resize(size_t(cells));
            const size_t limit = std::min<size_t>(capacity, 16u << 20);
            for (Word i = 0; i < lights.size() && words <= limit; ++i) {
                auto &l = lights[i];
                Vec p = place(l) - low;
                Cell a = glm::clamp(Cell(glm::floor((p - l.radius) / step)), Cell(0), dim - 1);
                Cell b = glm::clamp(Cell(glm::floor((p + l.radius) / step)), Cell(0), dim - 1);
                for (int z = a.z; z <= b.z; ++z)
                    for (int y = a.y; y <= b.y; ++y)
                        for (int x = a.x; x <= b.x; ++x) {
                            Cell c(x, y, z);
                            Vec delta = glm::max(glm::abs((Vec(c) + .5f) * step - p) - .5f * step, Vec(0));
                            if (glm::dot(delta, delta) <= l.radius * l.radius) {
                                buckets[flatten(c)].push_back(i);
                                words += 4;
                            }
                        }
            }
            if (words <= limit)
                break;
        }
        std::vector<Word> out;
        out.reserve(words);
        out.insert(out.end(), {bits(low.x), bits(low.y), bits(low.z), bits(1 / step), Word(dim.x),
                               Word(dim.y), Word(dim.z), Word(first * 4)});
        for (auto &l : lights) {
            auto rgb = glm::make_vec3(l.intensity);
            float power = glm::dot(rgb, Vec(.2126f, .7152f, .0722f));
            const Vec p = place(l);
            out.insert(out.end(), {bits(p.x), bits(p.y), bits(p.z), bits(1 / (l.radius * l.radius)), bits(rgb.x),
                                   bits(rgb.y), bits(rgb.z), bits(power)});
        }
        out.resize(first + buckets.size() * 2);
        std::vector<double> weights;
        std::vector<Word> small, large;
        for (Word k = 0; k < buckets.size(); ++k) {
            auto &list = buckets[k];
            if (list.empty())
                continue;
            Word n = Word(list.size()), base = Word(out.size());
            out[first + k * 2] = base * 4;
            out[first + k * 2 + 1] = n;
            Vec center = low + (Vec(k % dim.x, k / dim.x % dim.y, k / (dim.x * dim.y)) + .5f) * step;
            double total = 0;
            weights.clear();
            small.clear();
            large.clear();
            for (auto i : list) {
                auto &l = lights[i];
                Vec d = center - place(l);
                float d2 = glm::dot(d, d), t = d2 / (l.radius * l.radius);
                float falloff = std::max(.1f, 1 - t * t);
                float power = std::bit_cast<float>(out[8 + 8 * i + 7]);
                double w = power * falloff * falloff / (.16f + d2);
                total += w;
                weights.push_back(w);
            }
            for (Word j = 0; j < n; ++j) {
                // A uniform component preserves support for lights close to cell edges.
                double p = total > 0 ? .90 * weights[j] / total + .10 / n : 1.0 / n;
                weights[j] = n * p;
                out.insert(out.end(), {list[j], bits(1), j, bits(float(1 / p))});
                (weights[j] < 1 ? small : large).push_back(j);
            }
            while (!small.empty() && !large.empty()) {
                auto a = small.back(), b = large.back();
                small.pop_back();
                large.pop_back();
                out[base + 4 * a + 1] = bits(float(weights[a]));
                out[base + 4 * a + 2] = b;
                weights[b] -= 1 - weights[a];
                (weights[b] < 1 ? small : large).push_back(b);
            }
            // Resolve alias indirections once on the CPU. Word 3 stays untouched
            // so backward and forward references are both safe during conversion.
            if (packed) {
                for (Word j = 0; j < n; ++j) {
                    auto entry = base + 4 * j;
                    auto alias = out[entry + 2];
                    out[entry] |= list[alias] << 16;
                    out[entry + 2] = out[base + alias * 4 + 3];
                }
            }
        }
        return out;
    }
};
} // namespace vera
