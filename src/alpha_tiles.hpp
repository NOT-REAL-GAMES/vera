#pragma once
#include <vera/assets.hpp>
#include <cmath>
#include <cstdint>
#include <vector>

namespace vera {
// For CompactHit-compatible cutouts. Table page zero maps material IDs to
// one-based layers. Each following page has 16 two-bit tile states per word.
struct AlphaTiles {
    static constexpr uint32_t side = 1024, wordsPerLayer = 4096;
    std::vector<uint32_t> table;
    std::vector<uint8_t> alpha;

    static AlphaTiles build(const assets::Scene &scene, uint64_t maxBytes) {
        using M = assets::Material;
        constexpr uint64_t pixels = side * side;
        if (scene.materials.size() > wordsPerLayer)
            return {};
        uint32_t layers = 0;
        for (const auto &material : scene.materials) {
            const auto &m = material.values;
            if (m[M::alpha_cutoff] == 0)
                continue;
            const double offset = m[M::texel_offset];
            if (m[M::alpha_cutoff] != .5f || m[M::texture_width] != side || m[M::texture_height] != side ||
                !(offset >= 0 && offset <= UINT32_MAX && offset == std::trunc(offset)) ||
                uint64_t(offset) + pixels > scene.texels.size())
                return {};
            ++layers;
        }
        // The upload buffer and R8 image coexist during the first frame.
        const auto words = (layers + 1) * wordsPerLayer;
        if (!layers || words * sizeof(uint32_t) + 2 * layers * pixels > maxBytes)
            return {};
        AlphaTiles result;
        result.table.resize(words);
        result.alpha.resize(layers * pixels);
        uint32_t layer = 0;
        for (uint32_t id = 0; id < scene.materials.size(); ++id) {
            const auto &m = scene.materials[id].values;
            if (m[M::alpha_cutoff] == 0)
                continue;
            auto *dst = result.alpha.data() + layer * pixels;
            const auto *src = scene.texels.data() + uint32_t(m[M::texel_offset]);
            for (uint32_t i = 0; i < pixels; ++i)
                dst[i] = uint8_t(src[i] >> 24);
            result.table[id] = ++layer;
            auto *tiles = result.table.data() + layer * wordsPerLayer;
            // Four bilinear cells span five texels per axis. Include both
            // shared borders and wrap at the texture seams, as the sampler does.
            for (uint32_t y = 0; y < side / 4; ++y)
                for (uint32_t x = 0; x < side / 4; ++x) {
                    uint32_t mask = 0;
                    for (uint32_t v = 0; v <= 4; ++v) {
                        const auto *row = dst + ((4 * y + v) % side) * side;
                        for (uint32_t u = 0; u <= 4; ++u)
                            mask |= 1u << (row[(4 * x + u) % side] >> 7);
                    }
                    // 0 transparent, 1 opaque, 2 needs exact bilinear filtering.
                    tiles[y * 16 + x / 16] |= (mask - 1) << (2 * (x % 16));
                }
        }
        return result;
    }
};
} // namespace vera
