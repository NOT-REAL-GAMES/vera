#pragma once

#include <vera/assets.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <span>

// Static four-state alpha classification for resident cutouts. The dictionary
// lives only for this immutable snapshot: changes to texture residency, UVs or
// the triangle partition always produce a fresh mapping.
namespace vera::omm {
constexpr unsigned side = 1024, level = 5;
constexpr unsigned edge = 1u << level, slots = edge * edge, bytes = slots / 4;

// Vulkan Ray Opacity Micromap, bird curve. Scan subdivision digits from
// coarse to fine. The middle and last child reverse the curve orientation.
// https://docs.vulkan.org/spec/latest/chapters/raytraversal.html
constexpr unsigned address(unsigned u, unsigned v, bool upper, unsigned depth) {
    const unsigned diagonal = u + v + unsigned(upper);
    unsigned reversed = 0, result = 0;
    while (depth) {
        --depth;
        const unsigned x = (u >> depth) & 1;
        const unsigned odd = x ^ ((diagonal >> depth) & 1);
        const unsigned turn = odd & ((u ^ v) >> depth);
        const unsigned half = odd ? turn : (x ^ reversed);
        result = result * 4 + 2 * half + odd;
        reversed ^= turn;
    }
    return result;
}

struct Cooked {
    std::vector<std::uint32_t> indices;
    std::vector<std::uint8_t> data;
};

// Classify a conservative rectangle in constant time. A texel scores 0
// for transparent, 2 for solid, 1 in the safety band. Only a rectangle
// consisting entirely of zeros or entirely of twos admits a shortcut.
struct AlphaBounds {
    static constexpr unsigned pitch = side + 1;
    std::vector<unsigned> sums = std::vector<unsigned>(pitch * pitch);
    void reset(const std::uint32_t *texture) {
        for (unsigned y = 0; y < side; ++y) {
            unsigned score = 0;
            for (unsigned x = 0; x < side; ++x) {
                const auto a = *texture++ >> 24;
                score += (a > 125) + (a >= 130);
                sums[(y + 1) * pitch + x + 1] = score + sums[y * pitch + x + 1];
            }
        }
    }
    unsigned classify(int x, int y, unsigned width, unsigned height) const {
        if (width > side || height > side)
            return 2;
        // Shift to the base repeat, then split any seam-crossing rectangle.
        unsigned left = unsigned(x) % side, top = unsigned(y) % side, sum = 0;
        auto rectangle = [&](unsigned x0, unsigned y0, unsigned x1, unsigned y1) {
            return sums[y1 * pitch + x1] - sums[y1 * pitch + x0] - sums[y0 * pitch + x1] +
                   sums[y0 * pitch + x0];
        };
        auto right = std::min(side, left + width), bottom = std::min(side, top + height);
        sum += rectangle(left, top, right, bottom);
        if (left + width > side) {
            sum += rectangle(0, top, left + width - side, bottom);
            if (top + height > side)
                sum += rectangle(0, 0, left + width - side, top + height - side);
        }
        if (top + height > side)
            sum += rectangle(left, 0, right, top + height - side);
        return sum == 0 ? 0u : (sum == 2 * width * height ? 1u : 2u);
    }
};

struct Key {
    std::uint32_t material;
    std::array<float, 6> uv;
    auto operator<=>(const Key &) const = default;
};

inline Cooked cook(const assets::Scene &scene, std::span<const std::uint32_t> indices) {
    // Put a ceiling on CPU work and upload size. Outside these limits the
    // unmodified ray query shader still tests coverage on every candidate.
    if (indices.empty() || indices.size() % 3 || indices.size() / 3 > (1u << 22))
        return {};
    std::map<Key, std::uint32_t> unique;
    Cooked result;
    result.indices.reserve(indices.size() / 3);
    for (size_t i = 0; i < indices.size(); i += 3) {
        Key k{};
        k.material = scene.vertices[indices[i]].material;
        for (unsigned j = 0; j < 3; ++j) {
            const auto &v = scene.vertices[indices[i + j]];
            if (!(std::abs(v.uv[0]) <= 64.f && std::abs(v.uv[1]) <= 64.f))
                return {};
            k.uv[j * 2] = v.uv[0];
            k.uv[j * 2 + 1] = v.uv[1];
        }
        const auto id = unique.try_emplace(k, std::uint32_t(unique.size())).first->second;
        if (unique.size() > 16384)
            return {};
        result.indices.push_back(id);
    }
    result.data.resize(unique.size() * bytes);
    // The sorted keys group per-material work, reusing one 4 MiB prefix sum.
    AlphaBounds bounds;
    unsigned material = ~0u, textures = 0;
    bool useful = false;
    for (const auto &[k, id] : unique) {
        if (k.material != material) {
            if (++textures > 64)
                return {};
            material = k.material;
            using M = assets::Material;
            const auto &m = scene.materials[material].values;
            if (m[M::geometry_opacity] != 1 || m[M::transmission_weight] != 0 || m[M::alpha_cutoff] != .5f ||
                m[M::graph_block] > 0 || m[M::texture_width] != side || m[M::texture_height] != side)
                return {};
            const double start = m[M::texel_offset];
            if (!(start >= 0 && start + side * side <= double(scene.texels.size())))
                return {};
            bounds.reset(scene.texels.data() + size_t(start));
        }
        const auto &uv = k.uv;
        // The three vertices bound all possible interpolants. Include both
        // bilinear taps and one extra texel per side for FP32 interpolation
        // and sampler rounding at the bounded UV magnitude.
        auto extent = [&](unsigned axis, int u, int v, int step) {
            double du = (double(uv[axis + 2]) - uv[axis]) * (side / edge);
            double dv = (double(uv[axis + 4]) - uv[axis]) * (side / edge);
            double origin = double(uv[axis]) * side - .5 + u * du + v * dv;
            int first = int(std::floor(origin + std::min({0., step * du, step * dv}))) - 1;
            int last = int(std::floor(origin + std::max({0., step * du, step * dv}))) + 2;
            return std::pair{first, unsigned(last - first + 1)};
        };
        for (unsigned y = 0; y < edge; ++y)
            for (unsigned x = 0; x + y < edge; ++x)
                for (unsigned flip = 0; flip <= 1 && x + y + flip < edge; ++flip) {
                    const int step = flip ? -1 : 1;
                    auto [u, w] = extent(0, x + flip, y + flip, step);
                    auto [v, h] = extent(1, x + flip, y + flip, step);
                    const unsigned state = bounds.classify(u, v, w, h);
                    const unsigned slot = address(x, y, flip, level);
                    result.data[bytes * id + slot / 4] |= std::uint8_t(state << (2 * (slot % 4)));
                    useful |= state != 2;
                }
    }
    if (!useful)
        return {};
    return result;
}
} // namespace vera::omm
