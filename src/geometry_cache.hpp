#pragma once
#include <glm/glm.hpp>
#include "hit_cache.hpp"
#include <array>
#include <bit>
#include <cstdint>
#include <unordered_map>

namespace vera {
// Reorder only uploaded indices and vertices. CPU triangles, source offsets,
// BLAS primitive order, draw ranges and atlas clusters keep their original IDs.
inline std::vector<uint32_t> firstUseMap(size_t vertices, std::span<const uint32_t> indices) {
    std::vector<uint32_t> mapping(vertices, UINT32_MAX);
    uint32_t next = 0;
    for (uint32_t i : indices)
        if (mapping[i] == UINT32_MAX)
            mapping[i] = next++;
    for (auto &index : mapping)
        if (index == UINT32_MAX)
            index = next++;
    return mapping;
}

// Only for CompactHit::tags compatible scenes, where every UV is exactly
// representable as a half. Full float normals remain in the shading buffer.
struct VisibilityVertex {
    float position[3];
    uint32_t uv;
    uint32_t material;
    static VisibilityVertex encode(const assets::Vertex &v) {
        return {
            {v.position[0], v.position[1], v.position[2]}, glm::packHalf2x16({v.uv[0], v.uv[1]}), v.material};
    }
};
static_assert(sizeof(VisibilityVertex) == 20 && offsetof(VisibilityVertex, uv) == 12);

// Binding 26, see hit_cache.slang. Represent only the contiguous extent of
// cutout triangles. A zero count always selects the existing CompactHit buffer.
// Dictionary keys include ordered UVs and the entire material tag. The ordinary
// prefix stream has exactly one uint4 per triangle in the extent.
struct CoverageCache {
    using Key = std::array<uint32_t, 4>;
    struct Hash {
        size_t operator()(const Key &key) const {
            size_t h = 0;
            for (auto word : key)
                h ^= word + 0x9e3779b9u + (h << 6u) + (h >> 2u);
            return h;
        }
    };
    static std::vector<uint32_t> build(const assets::Scene &scene, std::span<const uint32_t> indices,
                                       std::span<const uint32_t> tags, bool dictionary, uint64_t bytes) {
        auto tag = [&](size_t i) { return tags[scene.vertices[indices[3 * i]].material]; };
        size_t first = 0, last = indices.size() / 3;
        while (first < last && !(tag(first) & CompactHit::cutout))
            ++first;
        while (first < last && !(tag(last - 1) & CompactHit::cutout))
            --last;
        const size_t count = last - first;
        const size_t base = 4 + (dictionary ? (count + 1) / 2 : 0);
        if (!count || base + (dictionary ? 4 : 4 * count) > bytes / 4)
            return {};
        std::vector<uint32_t> result(base);
        result[0] = uint32_t(first);
        result[1] = uint32_t(count);
        result[2] = uint32_t(base * 4);
        std::unordered_map<Key, uint32_t, Hash> table;
        if (!dictionary)
            result.reserve(base + 4 * count);
        for (size_t i = 0; i < count; ++i) {
            Key key{};
            const auto material = tag(i + first);
            if (material & CompactHit::cutout) {
                key[3] = material;
                for (unsigned j = 0; j < 3; ++j) {
                    const auto *uv = scene.vertices[indices[3 * (first + i) + j]].uv;
                    key[j] = glm::packHalf2x16({uv[0], uv[1]});
                }
            }
            if (dictionary) {
                auto [it, inserted] = table.try_emplace(key, uint32_t(table.size()));
                if (it->second > UINT16_MAX || (inserted && result.size() + 4 > bytes / 4))
                    return {};
                result[4 + i / 2] |= it->second << (16 * (i & 1));
                if (!inserted)
                    continue;
            }
            result.insert(result.end(), key.begin(), key.end());
        }
        return result;
    }
};
} // namespace vera
