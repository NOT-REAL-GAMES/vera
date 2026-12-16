#pragma once

#include <vera/assets.hpp>
#include <glm/packing.hpp>
#include <cmath>
#include <span>

namespace vera {
// Compact records are used only for resident scenes that can losslessly
// encode all UVs. The first 16 bytes suffice for a cutout candidate.
struct CompactHit {
    uint32_t uv[3], tag;
    uint32_t octNormal[3], geometricNormal;
    static constexpr uint32_t plainBase = 1u << 31, cutout = 1u << 30;

    // Return an empty list to retain the general full-precision cache.
    static std::vector<uint32_t> tags(const assets::Scene &scene) {
        using M = assets::Material;
        std::vector<uint32_t> result;
        if (scene.materials.size() > cutout)
            return {};
        for (const auto &mat : scene.materials) {
            const auto &v = mat.values;
            const bool array = v[M::texture_width] == 1024 && v[M::texture_height] == 1024;
            if (v[M::geometry_opacity] != 1 || v[M::transmission_weight] != 0)
                return {};
            uint32_t bits = uint32_t(result.size());
            if (array && v[M::base_weight] == 1 && v[M::base_color] == 1 && v[M::base_color + 1] == 1 &&
                v[M::base_color + 2] == 1 && v[M::emission_luminance] == 0)
                bits |= plainBase;
            if (v[M::alpha_cutoff] != 0) {
                if (!array || v[M::alpha_cutoff] != 0.5f)
                    return {};
                bits |= cutout;
            }
            result.push_back(bits);
        }
        for (const auto &v : scene.vertices) {
            glm::vec2 tex(v.uv[0], v.uv[1]);
            glm::vec3 n(v.normal[0], v.normal[1], v.normal[2]);
            if (glm::unpackHalf2x16(glm::packHalf2x16(tex)) != tex ||
                !(std::abs(glm::dot(n, n) - 1.f) < 1e-4f))
                return {};
        }
        return result;
    }
    static uint32_t encodeNormal(glm::vec3 n) {
        auto xy = glm::vec2(n) / (std::abs(n.x) + std::abs(n.y) + std::abs(n.z));
        if (n.z < 0)
            xy = glm::vec2((1.f - std::abs(xy.y)) * (xy.x < 0 ? -1.f : 1.f),
                           (1.f - std::abs(xy.x)) * (xy.y < 0 ? -1.f : 1.f));
        return glm::packSnorm2x16(xy);
    }
    static void fill(CompactHit *dst, const assets::Scene &scene, std::span<const uint32_t> indices,
                     std::span<const uint32_t> materialTags, bool geometricNormals = false,
                     std::span<const uint32_t> order = {}) {
        for (size_t face = 0; face < indices.size() / 3; ++face) {
            const auto i = 3 * (order.empty() ? face : order[face]);
            CompactHit hit{};
            hit.tag = materialTags[scene.vertices[indices[i]].material];
            for (unsigned j = 0; j < 3; ++j) {
                const auto &v = scene.vertices[indices[i + j]];
                hit.uv[j] = glm::packHalf2x16({v.uv[0], v.uv[1]});
                hit.octNormal[j] = encodeNormal({v.normal[0], v.normal[1], v.normal[2]});
            }
            // Both the GI Jacobian and secondary shadow origins need the triangle plane.
            if (geometricNormals) {
                auto position = [&](size_t j) {
                    auto p = scene.vertices[indices[i + j]].position;
                    return glm::vec3(p[0], p[1], p[2]);
                };
                auto e = glm::cross(position(1) - position(0), position(2) - position(0));
                hit.geometricNormal = glm::dot(e, e) > 0 ? encodeNormal(e) : hit.octNormal[0];
            }
            *dst++ = hit;
        }
    }
};
static_assert(sizeof(CompactHit) == 32);
} // namespace vera
