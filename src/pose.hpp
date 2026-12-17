#pragma once
#include <array>
#include <cstdint>
#include <vector>
#include <vera/assets.hpp>

namespace vera::assets {
using Mat4 = std::array<float, 16>; // row-major, translation in elements 3, 7, 11

struct Pose {
    std::vector<Mat4> joints; // global joint transform * inverse bind
    std::vector<float> weights;
};

// Sample a clip (or the rest pose when clip < 0) and compose joint matrices.
Pose evaluate(const Actor &actor, int clip, float seconds);

// Compose skin matrices from host-supplied global joint transforms (row-major).
Pose skinFromGlobals(const Actor &actor, const float *globals4x4, std::uint32_t count);

// CPU reference deformer. Writes world-space vertices with local material indices.
void deform(const Actor &actor, const Pose &pose, std::vector<Vertex> &out);
} // namespace vera::assets
