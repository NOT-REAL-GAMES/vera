#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>
#include <vera/assets.hpp>

namespace vera::assets {
using Mat4 = std::array<float, 16>; // row-major, translation in elements 3, 7, 11

struct Pose {
    std::vector<Mat4> joints; // global joint transform * inverse bind
    std::vector<float> weights;
};

// Reusable working storage for evaluate. Keep one per actor so repeated
// evaluation of the same actor reaches a steady state without allocating.
struct PoseScratch {
    std::vector<std::array<float, 3>> translation, scale;
    std::vector<std::array<float, 4>> rotation;
    std::vector<Mat4> globals;
    std::vector<unsigned char> state;
    std::vector<std::pair<int, std::size_t>> nodeMap; // sorted (glTF node, actor node)
    std::vector<float> value;
};

// Sample a clip (or the rest pose when clip < 0) and compose joint matrices.
Pose evaluate(const Actor &actor, int clip, float seconds);
// Same as above, writing into pose and reusing scratch and pose capacity.
void evaluate(const Actor &actor, int clip, float seconds, Pose &pose, PoseScratch &scratch);

// Compose skin matrices from host-supplied global joint transforms (row-major).
Pose skinFromGlobals(const Actor &actor, const float *globals4x4, std::uint32_t count);

// CPU reference deformer. Writes world-space vertices with local material indices.
void deform(const Actor &actor, const Pose &pose, std::vector<Vertex> &out);
} // namespace vera::assets
